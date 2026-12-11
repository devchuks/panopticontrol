#pragma once

// Builds fake NTFS file records and a fake drive holding them, for tests.
// Records are written the way NTFS writes them (header, attributes, end marker, then the
// update-sequence fixups), so the real parser and scanner read them unchanged.

#include "core/mft_parser.h"
#include "core/volume_reader.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pc::test {

inline std::uint64_t file_ref(std::uint64_t record, std::uint16_t sequence) {
    return record | (std::uint64_t{sequence} << 48);
}

class RecordBuilder {
public:
    explicit RecordBuilder(std::uint16_t sequence = 1, bool directory = false, std::uint64_t base_ref = 0,
                           bool in_use = true, std::size_t size = 1024)
        : sequence_(sequence), directory_(directory), in_use_(in_use), base_(base_ref), size_(size) {}

    RecordBuilder& standard_info(std::uint32_t attributes, std::uint64_t modified_filetime) {
        std::vector<std::byte> v(0x48);
        put<std::uint64_t>(v, 0x08, modified_filetime);
        put<std::uint32_t>(v, 0x20, attributes);
        return resident(attr_type::standard_information, v);
    }

    RecordBuilder& file_name(std::uint64_t parent_record, std::uint16_t parent_sequence, std::u16string_view name,
                             NameSpace space = NameSpace::win32) {
        std::vector<std::byte> v(0x42 + name.size() * 2);
        put<std::uint64_t>(v, 0x00, file_ref(parent_record, parent_sequence));
        v[0x40] = static_cast<std::byte>(name.size());
        v[0x41] = static_cast<std::byte>(space);
        std::memcpy(v.data() + 0x42, name.data(), name.size() * 2);
        return resident(attr_type::file_name, v);
    }

    RecordBuilder& resident_data(std::uint32_t length, std::u16string_view stream = u"") {
        return resident(attr_type::data, std::vector<std::byte>(length), stream);
    }

    RecordBuilder& nonresident_data(std::uint64_t size, std::uint64_t allocated, std::u16string_view stream = u"",
                                    std::uint64_t start_vcn = 0, std::optional<std::uint64_t> compressed_total = {},
                                    std::uint16_t flags = 0) {
        const std::size_t header = compressed_total ? 0x48 : 0x40;
        const std::size_t runs = align8(header + stream.size() * 2);
        std::vector<std::byte> a(align8(runs + 1));
        put<std::uint32_t>(a, 0x00, attr_type::data);
        put<std::uint32_t>(a, 0x04, static_cast<std::uint32_t>(a.size()));
        a[0x08] = std::byte{1};
        a[0x09] = static_cast<std::byte>(stream.size());
        put<std::uint16_t>(a, 0x0A, static_cast<std::uint16_t>(header));
        put<std::uint16_t>(a, 0x0C, flags);
        put<std::uint64_t>(a, 0x10, start_vcn);
        put<std::uint16_t>(a, 0x20, static_cast<std::uint16_t>(runs));
        put<std::uint64_t>(a, 0x28, allocated);
        put<std::uint64_t>(a, 0x30, size);
        put<std::uint64_t>(a, 0x38, size);
        if (compressed_total) put<std::uint64_t>(a, 0x40, *compressed_total);
        std::memcpy(a.data() + header, stream.data(), stream.size() * 2);
        attributes_.insert(attributes_.end(), a.begin(), a.end());
        return *this;
    }

    // A resident $ATTRIBUTE_LIST naming the records that hold this file's attributes.
    RecordBuilder& attribute_list(const std::vector<std::uint64_t>& records) {
        std::vector<std::byte> v(records.size() * 0x20);
        for (std::size_t i = 0; i < records.size(); ++i) {
            put<std::uint32_t>(v, i * 0x20, 0x80);           // attribute type ($DATA)
            put<std::uint16_t>(v, i * 0x20 + 4, 0x20);       // entry length
            put<std::uint64_t>(v, i * 0x20 + 0x10, records[i] | (std::uint64_t{1} << 48));
        }
        return resident(0x20, v);
    }

    // Add raw attribute bytes (for damaged-record tests).
    RecordBuilder& raw(const std::vector<std::byte>& bytes) {
        attributes_.insert(attributes_.end(), bytes.begin(), bytes.end());
        return *this;
    }

    // The record without fixups applied (what the parser sees after restore_mft_record).
    std::vector<std::byte> plain() const {
        std::vector<std::byte> r(size_);
        std::memcpy(r.data(), "FILE", 4);
        const std::size_t usa_words = size_ / 512 + 1;
        put<std::uint16_t>(r, 0x04, 0x30);
        put<std::uint16_t>(r, 0x06, static_cast<std::uint16_t>(usa_words));
        put<std::uint16_t>(r, 0x10, sequence_);
        put<std::uint16_t>(r, 0x12, 1);
        const std::size_t first = align8(0x30 + usa_words * 2);
        put<std::uint16_t>(r, 0x14, static_cast<std::uint16_t>(first));
        put<std::uint16_t>(r, 0x16, static_cast<std::uint16_t>((in_use_ ? 1 : 0) | (directory_ ? 2 : 0)));
        put<std::uint64_t>(r, 0x20, base_);
        if (first + attributes_.size() + 8 > size_) throw std::length_error("fake record too big");
        std::memcpy(r.data() + first, attributes_.data(), attributes_.size());
        const std::size_t end = first + attributes_.size();
        put<std::uint32_t>(r, end, attr_type::end);
        put<std::uint32_t>(r, 0x18, static_cast<std::uint32_t>(end + 8));
        put<std::uint32_t>(r, 0x1C, static_cast<std::uint32_t>(size_));
        return r;
    }

    // The record as it lies on disk: the last two bytes of each 512-byte block moved into the
    // update sequence array and replaced by the marker.
    std::vector<std::byte> build(std::uint16_t marker = 0x0A0B) const {
        auto r = plain();
        put<std::uint16_t>(r, 0x30, marker);
        for (std::size_t block = 1; block <= size_ / 512; ++block) {
            const std::size_t trailer = block * 512 - 2;
            r[0x30 + block * 2] = r[trailer];
            r[0x30 + block * 2 + 1] = r[trailer + 1];
            put<std::uint16_t>(r, trailer, marker);
        }
        return r;
    }

    template <typename T>
    static void put(std::vector<std::byte>& v, std::size_t offset, T value) {
        std::memcpy(v.data() + offset, &value, sizeof(T));
    }
    static std::size_t align8(std::size_t n) { return (n + 7) & ~std::size_t{7}; }

private:
    RecordBuilder& resident(std::uint32_t type, const std::vector<std::byte>& value, std::u16string_view stream = u"") {
        const std::size_t name_offset = 0x18;
        const std::size_t value_offset = align8(name_offset + stream.size() * 2);
        std::vector<std::byte> a(align8(value_offset + value.size()));
        put<std::uint32_t>(a, 0x00, type);
        put<std::uint32_t>(a, 0x04, static_cast<std::uint32_t>(a.size()));
        a[0x09] = static_cast<std::byte>(stream.size());
        put<std::uint16_t>(a, 0x0A, static_cast<std::uint16_t>(name_offset));
        put<std::uint32_t>(a, 0x10, static_cast<std::uint32_t>(value.size()));
        put<std::uint16_t>(a, 0x14, static_cast<std::uint16_t>(value_offset));
        std::memcpy(a.data() + name_offset, stream.data(), stream.size() * 2);
        if (!value.empty()) std::memcpy(a.data() + value_offset, value.data(), value.size());
        attributes_.insert(attributes_.end(), a.begin(), a.end());
        return *this;
    }

    std::uint16_t sequence_;
    bool directory_;
    bool in_use_;
    std::uint64_t base_;
    std::size_t size_;
    std::vector<std::byte> attributes_;
};

// A drive held in memory. Record i of the MFT is stored in whichever extent covers it, so a
// fragmented MFT (extents out of disk order) is easy to fake.
class FakeVolume final : public VolumeReader {
public:
    FakeVolume(std::vector<std::vector<std::byte>> records, std::vector<DiskExtent> extents,
               VolumeGeometry geometry = {})
        : geometry_(geometry), extents_(std::move(extents)) {
        geometry_.mft_valid_bytes = records.size() * geometry_.bytes_per_record;
        const std::uint64_t per_cluster = geometry_.bytes_per_cluster / geometry_.bytes_per_record;
        std::uint64_t disk_clusters = 0;
        for (const auto& e : extents_) {
            if (e.first_cluster != DiskExtent::hole) disk_clusters = std::max(disk_clusters, e.first_cluster + e.clusters);
        }
        disk_.resize(disk_clusters * geometry_.bytes_per_cluster);
        std::size_t index = 0;
        for (const auto& e : extents_) {
            for (std::uint64_t slot = 0; slot < e.clusters * per_cluster; ++slot, ++index) {
                if (index >= records.size() || e.first_cluster == DiskExtent::hole) continue;
                const auto offset = e.first_cluster * geometry_.bytes_per_cluster + slot * geometry_.bytes_per_record;
                std::copy(records[index].begin(), records[index].end(), disk_.begin() + static_cast<std::ptrdiff_t>(offset));
            }
        }
        // (A layout with clusters smaller than a record holds nothing: the scanner refuses it anyway.)
        if (index < records.size() && per_cluster != 0) throw std::length_error("extents too small for the records");
    }

    std::optional<VolumeGeometry> geometry() override { return geometry_; }
    std::optional<std::vector<DiskExtent>> mft_extents() override { return extents_; }
    bool read(std::uint64_t offset, std::span<std::byte> out) override {
        ++reads;
        if (fail_reads || offset % geometry_.bytes_per_sector != 0 || out.size() % geometry_.bytes_per_sector != 0 ||
            offset + out.size() > disk_.size()) {
            return false;
        }
        std::copy_n(disk_.begin() + static_cast<std::ptrdiff_t>(offset), out.size(), out.begin());
        return true;
    }
    std::string last_error() const override { return "fake read failed"; }

    bool fail_reads = false;
    int reads = 0;

private:
    VolumeGeometry geometry_;
    std::vector<DiskExtent> extents_;
    std::vector<std::byte> disk_;
};

}  // namespace pc::test
