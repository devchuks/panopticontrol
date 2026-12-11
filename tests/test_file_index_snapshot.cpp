#include "core/file_index_snapshot.h"
#include <gtest/gtest.h>

#include <sstream>

namespace {

const pc::IndexCheckpoint checkpoint{42, {7, 12, 100}};

pc::FileIndex tiny_index() {
    pc::FileIndexBuilder builder("C:", 4096, 32);
    pc::ParsedRecord root;
    root.in_use = true;
    root.is_directory = true;
    root.sequence = 1;
    builder.add(5, root);

    pc::ParsedRecord file;
    file.in_use = true;
    file.sequence = 3;
    file.has_data = true;
    file.data_size = 700;
    file.data_allocated = 4096;
    file.names = {{{5, 1}, u"report.txt", pc::NameSpace::win32}};
    builder.add(20, file);
    return builder.finish();
}

std::optional<pc::FileIndex> reopen(std::string contents, pc::IndexCheckpoint cp,
                                    std::uint64_t allowance = 10'000) {
    auto shared = std::make_shared<const std::string>(std::move(contents));
    return pc::FileIndexSnapshot::open(std::as_bytes(std::span(*shared)), shared, cp, allowance);
}

TEST(FileIndexSnapshot, ReopensCompactIndexAndPreservesUpdates) {
    const auto original = tiny_index();
    std::ostringstream output;
    ASSERT_TRUE(pc::FileIndexSnapshot::write(output, original, checkpoint));
    auto reopened = reopen(output.str(), checkpoint);
    ASSERT_TRUE(reopened);
    const auto found = reopened->search(pc::SearchQuery{});
    ASSERT_EQ(found.entries.size(), 1u);
    EXPECT_EQ(reopened->path(found.entries.front()), "C:\\report.txt");
    EXPECT_EQ(reopened->dir_info(0).allocated, 4096u);
    pc::IndexUpdate update;
    update.slot = 20;
    update.sequence = 3;
    update.size = 701;
    update.allocated = 8192;
    update.names = {{{5, 1}, "report.txt"}};
    reopened->apply(std::span(&update, 1), "");
    EXPECT_EQ(reopened->dir_info(0).allocated, 8192u);
}

TEST(FileIndexSnapshot, RejectsTruncatedCorruptMismatchedAndOversizedCache) {
    const auto original = tiny_index();
    std::ostringstream output;
    ASSERT_TRUE(pc::FileIndexSnapshot::write(output, original, checkpoint));
    std::ostringstream capped;
    EXPECT_FALSE(pc::FileIndexSnapshot::write(capped, original, checkpoint, {}, {}, 128));
    auto bytes = output.str();
    EXPECT_FALSE(reopen(bytes, checkpoint, 12));
    EXPECT_FALSE(reopen(bytes, {43, checkpoint.cursor}));
    bytes[bytes.size() / 2] ^= 1;
    EXPECT_FALSE(reopen(bytes, checkpoint));
    bytes.pop_back();
    EXPECT_FALSE(reopen(bytes, checkpoint));
}

}  // namespace
