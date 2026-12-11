#include "core/mft_parser.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace pc {
namespace {

constexpr std::array file_signature{std::byte{'F'}, std::byte{'I'}, std::byte{'L'}, std::byte{'E'}};
constexpr std::size_t sequence_stride = 512;  // NTFS update sequence stride, independent of drive alignment.
constexpr std::size_t word_size = 2;
constexpr std::size_t first_trailer = sequence_stride - word_size;
constexpr std::size_t earliest_sequence_offset = 42;  // The fixed NTFS 3 FILE header fields.

static_assert(std::endian::native == std::endian::little, "NTFS structures are little-endian");

template <typename T>
T read(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

std::uint16_t read_word(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    const auto low = std::to_integer<std::uint16_t>(bytes[offset]);
    const auto high = std::to_integer<std::uint16_t>(bytes[offset + 1]);
    return static_cast<std::uint16_t>(low | (high << 8));
}

}  // namespace

bool restore_mft_record(std::span<std::byte> record) noexcept {
    if (record.size() < sequence_stride || record.size() % sequence_stride != 0 ||
        !std::equal(file_signature.begin(), file_signature.end(), record.begin())) {
        return false;
    }

    const std::size_t strides = record.size() / sequence_stride;
    const std::size_t sequence_offset = read_word(record, 4);
    const std::size_t sequence_words = read_word(record, 6);
    // The first word is the marker. One saved word follows for each stride.
    if (sequence_words != strides + 1 || sequence_offset % word_size != 0 ||
        sequence_offset < earliest_sequence_offset || sequence_offset > first_trailer ||
        sequence_words > (first_trailer - sequence_offset) / word_size) {
        return false;
    }

    const auto marker = read_word(record, sequence_offset);
    for (std::size_t block = 1; block <= strides; ++block) {
        if (read_word(record, block * sequence_stride - word_size) != marker) {
            return false;
        }
    }

    for (std::size_t block = 1; block <= strides; ++block) {
        const auto trailer = block * sequence_stride - word_size;
        const auto saved_word = sequence_offset + block * word_size;
        record[trailer] = record[saved_word];
        record[trailer + 1] = record[saved_word + 1];
    }
    return true;
}

namespace {

// FILE record header offsets.
constexpr std::size_t hdr_sequence = 0x10, hdr_first_attribute = 0x14, hdr_flags = 0x16,
                      hdr_used_size = 0x18, hdr_base = 0x20;
constexpr std::uint16_t flag_in_use = 0x1, flag_directory = 0x2;
// Attribute header offsets.
constexpr std::size_t at_type = 0x00, at_length = 0x04, at_nonresident = 0x08, at_name_length = 0x09,
                      at_name_offset = 0x0A, at_flags = 0x0C;
constexpr std::size_t res_value_length = 0x10, res_value_offset = 0x14, resident_header = 0x18;
constexpr std::size_t nr_start_vcn = 0x10, nr_allocated = 0x28, nr_size = 0x30, nr_total_allocated = 0x40,
                      nonresident_header = 0x40, compressed_header = 0x48;
constexpr std::uint16_t at_flag_compressed = 0x0001, at_flag_sparse = 0x8000;

constexpr std::u16string_view wof_stream = u"WofCompressedData";

// The value of a resident attribute, or an empty span if it doesn't fit inside the attribute.
std::span<const std::byte> resident_value(std::span<const std::byte> a) {
    if (a.size() < resident_header) return {};
    const auto length = read<std::uint32_t>(a, res_value_length);
    const auto offset = read<std::uint16_t>(a, res_value_offset);
    if (offset < resident_header || offset > a.size() || length > a.size() - offset) return {};
    return a.subspan(offset, length);
}

std::u16string_view utf16_at(std::span<const std::byte> bytes, std::size_t offset, std::size_t chars) {
    // NTFS stores names as UTF-16LE at 2-byte aligned offsets inside the record.
    return {reinterpret_cast<const char16_t*>(bytes.data() + offset), chars};
}

}  // namespace

bool parse_file_record(std::span<const std::byte> record, ParsedRecord& out) {
    out.in_use = false;
    out.is_directory = false;
    out.has_standard_info = out.has_data = out.has_wof = false;
    out.attributes = 0;
    out.modified = out.data_size = out.data_allocated = out.wof_allocated = 0;
    out.base = {};
    out.names.clear();
    out.attribute_records.clear();
    out.attribute_list_elsewhere = false;

    if (record.size() < 0x30 || !std::equal(file_signature.begin(), file_signature.end(), record.begin())) {
        return false;
    }
    const auto flags = read<std::uint16_t>(record, hdr_flags);
    out.sequence = read<std::uint16_t>(record, hdr_sequence);
    out.in_use = (flags & flag_in_use) != 0;
    if (!out.in_use) return true;
    out.is_directory = (flags & flag_directory) != 0;
    out.base = FileRef::from(read<std::uint64_t>(record, hdr_base));

    const std::size_t used = read<std::uint32_t>(record, hdr_used_size);
    std::size_t pos = read<std::uint16_t>(record, hdr_first_attribute);
    if (used > record.size() || pos >= used || pos % 8 != 0) return false;

    while (true) {
        if (pos + 4 > used) return false;
        const auto type = read<std::uint32_t>(record, pos + at_type);
        if (type == attr_type::end) break;
        if (pos + 0x10 > used) return false;
        const std::size_t length = read<std::uint32_t>(record, pos + at_length);
        if (length < 0x18 || length % 8 != 0 || length > used - pos) return false;
        const auto a = record.subspan(pos, length);
        const bool nonresident = std::to_integer<std::uint8_t>(a[at_nonresident]) != 0;
        const std::size_t name_chars = std::to_integer<std::uint8_t>(a[at_name_length]);
        const std::size_t name_offset = read<std::uint16_t>(a, at_name_offset);
        if (name_chars != 0 && (name_offset + name_chars * 2 > length || name_offset % 2 != 0)) return false;
        const auto stream = name_chars == 0 ? std::u16string_view{} : utf16_at(a, name_offset, name_chars);
        const auto attr_flags = read<std::uint16_t>(a, at_flags);

        if (type == attr_type::standard_information && !nonresident) {
            const auto v = resident_value(a);
            if (v.size() >= 0x24) {
                out.has_standard_info = true;
                out.modified = read<std::uint64_t>(v, 0x08);
                out.attributes = read<std::uint32_t>(v, 0x20);
            }
        } else if (type == attr_type::file_name && !nonresident) {
            const auto v = resident_value(a);
            if (v.size() < 0x42) return false;
            const std::size_t chars = std::to_integer<std::uint8_t>(v[0x40]);
            if (0x42 + chars * 2 > v.size()) return false;
            out.names.push_back({FileRef::from(read<std::uint64_t>(v, 0x00)), utf16_at(v, 0x42, chars),
                                 static_cast<NameSpace>(std::to_integer<std::uint8_t>(v[0x41]) & 3)});
        } else if (type == attr_type::attribute_list) {
            if (nonresident) {
                out.attribute_list_elsewhere = true;
            } else {
                // Entries: type u32 @0, length u16 @4, ..., record reference u64 @0x10.
                const auto v = resident_value(a);
                for (std::size_t at = 0; at + 0x18 <= v.size();) {
                    const std::size_t entry = read<std::uint16_t>(v, at + 4);
                    if (entry < 0x18 || at + entry > v.size()) return false;
                    const auto ref = FileRef::from(read<std::uint64_t>(v, at + 0x10)).record;
                    if (std::find(out.attribute_records.begin(), out.attribute_records.end(), ref) ==
                        out.attribute_records.end()) {
                        out.attribute_records.push_back(ref);
                    }
                    at += entry;
                }
            }
        } else if (type == attr_type::data && (stream.empty() || stream == wof_stream)) {
            std::uint64_t size = 0, allocated = 0;
            bool first_piece = true;
            if (!nonresident) {
                if (resident_value(a).size() != read<std::uint32_t>(a, res_value_length)) return false;
                size = read<std::uint32_t>(a, res_value_length);  // lives inside the record: nothing extra on disk
            } else {
                if (length < nonresident_header) return false;
                // Only the piece starting at cluster 0 carries the sizes; later pieces just map clusters.
                first_piece = read<std::uint64_t>(a, nr_start_vcn) == 0;
                size = read<std::uint64_t>(a, nr_size);
                allocated = read<std::uint64_t>(a, nr_allocated);
                if ((attr_flags & (at_flag_compressed | at_flag_sparse)) != 0 && length >= compressed_header) {
                    allocated = read<std::uint64_t>(a, nr_total_allocated);
                }
            }
            if (first_piece) {
                if (stream.empty()) {
                    out.has_data = true;
                    out.data_size = size;
                    out.data_allocated = allocated;
                } else {
                    out.has_wof = true;
                    out.wof_allocated = allocated;
                }
            }
        }
        pos += length;
    }
    return true;
}

}  // namespace pc
