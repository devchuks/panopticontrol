#include "core/change_journal.h"
#include <gtest/gtest.h>

#include <array>
#include <vector>

namespace {

void put(std::span<std::byte> bytes, std::size_t at, std::uint64_t value, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) bytes[at + i] = std::byte((value >> (8 * i)) & 0xff);
}

std::vector<std::byte> record(std::uint64_t slot, std::int64_t usn) {
    std::vector<std::byte> bytes(64);
    put(bytes, 0, bytes.size(), 4);
    put(bytes, 4, 2, 2);
    put(bytes, 8, slot, 8);
    put(bytes, 24, usn, 8);
    put(bytes, 40, 0x200, 4);
    put(bytes, 56, 2, 2);
    put(bytes, 58, 60, 2);
    put(bytes, 60, 'x', 2);
    return bytes;
}

TEST(ChangeJournal, ResumesIncludingBoundariesOnlyOnMatchingVolumeAndJournal) {
    const pc::JournalRange range{{17, 23, 250}, 100, 150};
    EXPECT_TRUE(range.contains({17, 23, 150}));
    EXPECT_TRUE(range.contains({17, 23, 250}));
    EXPECT_FALSE(range.contains({17, 23, 149}));
    EXPECT_FALSE(range.contains({17, 23, 251}));
    EXPECT_FALSE(range.contains({18, 23, 150}));
    EXPECT_FALSE(range.contains({17, 24, 150}));
    const pc::JournalRange wrapped{{17, 23, 250}, 200, 150};
    EXPECT_FALSE(wrapped.contains({17, 23, 199}));
}

TEST(ChangeJournal, DeduplicatesSlotReuseAndReturnsKernelCursor) {
    std::vector<std::byte> bytes(8);
    put(bytes, 0, 200, 8);
    for (auto [ref, usn] : std::array{std::pair{1ull << 48 | 19, 100},
                                     std::pair{2ull << 48 | 19, 120},
                                     std::pair{3ull << 48 | 20, 150}}) {
        const auto next = record(ref, usn);
        bytes.insert(bytes.end(), next.begin(), next.end());
    }
    const auto result = pc::decode_journal_batch(100, bytes);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->next, 200);
    EXPECT_EQ(result->slots, (std::vector<std::uint32_t>{19, 20}));
}

TEST(ChangeJournal, RejectsTruncationUnexpectedVersionAndInvalidOffsets) {
    std::vector<std::byte> bytes(8);
    put(bytes, 0, 200, 8);
    const auto valid = record(33, 101);
    bytes.insert(bytes.end(), valid.begin(), valid.end());
    ASSERT_TRUE(pc::decode_journal_batch(100, bytes));
    EXPECT_FALSE(pc::decode_journal_batch(100, std::span(bytes).first(bytes.size() - 1)));
    auto damaged = bytes;
    put(damaged, 8 + 4, 3, 2);
    EXPECT_FALSE(pc::decode_journal_batch(100, damaged));
    damaged = bytes;
    put(damaged, 8 + 58, 64, 2);
    EXPECT_FALSE(pc::decode_journal_batch(100, damaged));
    put(bytes, 0, 101, 8);
    EXPECT_FALSE(pc::decode_journal_batch(100, bytes));
}

TEST(ChangeJournal, EmptyReadMayAdvancePastFilteredRecords) {
    std::vector<std::byte> bytes(8);
    put(bytes, 0, 200, 8);
    const auto result = pc::decode_journal_batch(100, bytes);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->next, 200);
    EXPECT_TRUE(result->slots.empty());
}

}  // namespace
