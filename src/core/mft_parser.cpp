#include "core/mft_parser.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace pc {
namespace {

constexpr std::array file_signature{std::byte{'F'}, std::byte{'I'}, std::byte{'L'}, std::byte{'E'}};
constexpr std::size_t sequence_stride = 512;  // NTFS update sequence stride, independent of drive alignment.
constexpr std::size_t word_size = 2;
constexpr std::size_t first_trailer = sequence_stride - word_size;
constexpr std::size_t earliest_sequence_offset = 42;  // The fixed NTFS 3 FILE header fields.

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

}  // namespace pc
