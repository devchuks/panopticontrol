#include "core/mft_parser.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace {

void put_word(std::span<std::byte> bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::byte>(value & 0xff);
    bytes[offset + 1] = static_cast<std::byte>(value >> 8);
}

std::array<std::byte, 1024> protected_record() {
    std::array<std::byte, 1024> record{std::byte{'F'}, std::byte{'I'}, std::byte{'L'}, std::byte{'E'}};
    put_word(record, 4, 48);
    put_word(record, 6, 3);
    put_word(record, 48, 0xb57c);
    put_word(record, 50, 0x0123);
    put_word(record, 52, 0x89ab);
    put_word(record, 510, 0xb57c);
    put_word(record, 1022, 0xb57c);
    return record;
}

}  // namespace

TEST(MftParser, RestoresBothProtectedWords) {
    auto record = protected_record();
    auto expected = record;
    put_word(expected, 510, 0x0123);
    put_word(expected, 1022, 0x89ab);

    EXPECT_TRUE(pc::restore_mft_record(record));
    EXPECT_EQ(record, expected);
}

TEST(MftParser, LeavesRecordUntouchedWhenALaterMarkerDoesNotMatch) {
    auto record = protected_record();
    put_word(record, 1022, 0x1111);
    const auto before = record;

    EXPECT_FALSE(pc::restore_mft_record(record));
    EXPECT_EQ(record, before);
}

TEST(MftParser, RejectsMarkersThatWouldComeFromTheFirstTrailer) {
    auto record = protected_record();
    put_word(record, 4, 506);
    put_word(record, 506, 0xb57c);
    put_word(record, 508, 0x0123);
    const auto before = record;

    EXPECT_FALSE(pc::restore_mft_record(record));
    EXPECT_EQ(record, before);
}

TEST(MftParser, RejectsWrongWordCount) {
    auto record = protected_record();
    put_word(record, 6, 2);

    EXPECT_FALSE(pc::restore_mft_record(record));
}

TEST(MftParser, RejectsTruncatedInputAndWrongSignature) {
    auto record = protected_record();
    EXPECT_FALSE(pc::restore_mft_record(std::span(record).first(1023)));

    record[0] = std::byte{'B'};
    EXPECT_FALSE(pc::restore_mft_record(record));
}
