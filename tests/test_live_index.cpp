// Live updates to the file list from the change journal: FileIndex::apply with re-read records.

#include "core/file_index.h"

#include <gtest/gtest.h>

#include <deque>
#include <string>

namespace {

constexpr std::uint64_t root = 5;

// Builds ParsedRecords the way the MFT parser would, keeping the names alive.
class Records {
public:
    pc::ParsedRecord dir(std::uint64_t parent, std::u16string name, std::uint16_t sequence = 1,
                         std::uint16_t parent_sequence = 1) {
        auto r = base(sequence);
        r.is_directory = true;
        add_name(r, parent, parent_sequence, std::move(name));
        return r;
    }
    pc::ParsedRecord file(std::uint64_t parent, std::u16string name, std::uint64_t size,
                          std::uint16_t sequence = 1, std::uint16_t parent_sequence = 1) {
        auto r = base(sequence);
        r.has_data = true;
        r.data_size = size;
        r.data_allocated = (size + 4095) / 4096 * 4096;
        add_name(r, parent, parent_sequence, std::move(name));
        return r;
    }
    void add_name(pc::ParsedRecord& r, std::uint64_t parent, std::uint16_t parent_sequence, std::u16string name) {
        names_.push_back(std::move(name));
        r.names.push_back({{parent, parent_sequence}, names_.back(), pc::NameSpace::win32});
    }

private:
    static pc::ParsedRecord base(std::uint16_t sequence) {
        pc::ParsedRecord r;
        r.in_use = r.has_standard_info = true;
        r.sequence = sequence;
        r.modified = (std::uint64_t{1'700'000'000} + 11'644'473'600ull) * 10'000'000ull;
        return r;
    }
    std::deque<std::u16string> names_;
};

// C:\A\a.txt (1000 B), C:\B\b.bin (5000 B), C:\Panopticontrol\log.txt (100 B)
class LiveIndex : public ::testing::Test {
protected:
    void SetUp() override {
        pc::FileIndexBuilder b("C:", 4096, 64);
        auto root_rec = rec.dir(root, u".");
        b.add(root, root_rec);
        b.add(16, rec.dir(root, u"A"));
        b.add(17, rec.dir(root, u"B"));
        b.add(18, rec.dir(root, u"Panopticontrol"));
        b.add(20, rec.file(16, u"a.txt", 1000));
        b.add(21, rec.file(17, u"b.bin", 5000));
        b.add(22, rec.file(18, u"log.txt", 100));
        index = b.finish();
    }
    std::vector<pc::FileChange> apply(std::vector<pc::IndexUpdate> updates, std::string_view excluded = "") {
        return index.apply(updates, excluded);
    }
    pc::IndexUpdate update(std::uint32_t slot, const pc::ParsedRecord& r) {
        return pc::index_update_from(slot, r, {});
    }
    std::uint64_t allocated(std::string_view path) {
        const auto dir = index.find_dir(path);
        EXPECT_TRUE(dir) << path;
        return dir ? index.dir_info(*dir).allocated : 0;
    }
    std::uint64_t files(std::string_view path) {
        const auto dir = index.find_dir(path);
        return dir ? index.dir_info(*dir).files : 0;
    }
    std::vector<std::string> found(std::string text) {
        pc::SearchQuery q;
        q.text = std::move(text);
        std::vector<std::string> out;
        for (const auto id : index.search(q).entries) out.push_back(index.path(id));
        return out;
    }

    Records rec;
    pc::FileIndex index;
};

TEST_F(LiveIndex, NewFileShowsUpAndAddsToFolderTotals) {
    const auto before = allocated("C:");
    const auto changes = apply({update(30, rec.file(16, u"movie.mp4", 1'000'000'000))});
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_TRUE(changes[0].created);
    EXPECT_FALSE(changes[0].before);
    ASSERT_TRUE(changes[0].after);
    EXPECT_EQ(changes[0].after->path, "C:\\A\\movie.mp4");
    EXPECT_EQ(found("movie"), std::vector<std::string>{"C:\\A\\movie.mp4"});
    EXPECT_EQ(allocated("C:\\A"), 4096u + 1'000'001'536u);
    EXPECT_EQ(allocated("C:"), before + 1'000'001'536u);
    EXPECT_EQ(files("C:\\A"), 2u);
}

TEST_F(LiveIndex, GrowingFileChangesTotalsByTheDifference) {
    const auto changes = apply({update(21, rec.file(17, u"b.bin", 50'000))});
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_FALSE(changes[0].created);
    EXPECT_EQ(changes[0].before->size, 5000u);
    EXPECT_EQ(changes[0].after->size, 50'000u);
    EXPECT_EQ(allocated("C:\\B"), 53'248u);
    EXPECT_EQ(files("C:\\B"), 1u);
}

TEST_F(LiveIndex, DeletedFileDisappears) {
    pc::ParsedRecord vacant;  // not in use
    const auto changes = apply({pc::index_update_from(20, vacant, {})});
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_TRUE(changes[0].before);
    EXPECT_FALSE(changes[0].after);
    EXPECT_TRUE(found("a.txt").empty());
    EXPECT_EQ(allocated("C:\\A"), 0u);
    EXPECT_EQ(files("C:"), 2u);
}

TEST_F(LiveIndex, MoveAndRenameUpdateBothFolders) {
    apply({update(20, rec.file(17, u"renamed.txt", 1000))});
    EXPECT_TRUE(found("a.txt").empty());
    EXPECT_EQ(found("renamed"), std::vector<std::string>{"C:\\B\\renamed.txt"});
    EXPECT_EQ(allocated("C:\\A"), 0u);
    EXPECT_EQ(allocated("C:\\B"), 8192u + 4096u);  // b.bin + the moved a.txt
}

TEST_F(LiveIndex, NewFolderAndItsFileInOneBatchInAnyOrder) {
    // The file comes first in the batch; its parent folder is created in the same batch.
    apply({update(31, rec.file(30, u"inside.dat", 10'000)), update(30, rec.dir(16, u"New"))});
    EXPECT_EQ(found("inside"), std::vector<std::string>{"C:\\A\\New\\inside.dat"});
    EXPECT_EQ(allocated("C:\\A\\New"), 12'288u);
    EXPECT_EQ(allocated("C:\\A"), 4096u + 12'288u);
}

TEST_F(LiveIndex, MovingAFolderMovesItsContentsAndTotals) {
    apply({update(16, rec.dir(17, u"A"))});  // C:\A -> C:\B\A
    EXPECT_EQ(found("a.txt"), std::vector<std::string>{"C:\\B\\A\\a.txt"});
    EXPECT_EQ(allocated("C:\\B"), 4096u + 8192u);
    EXPECT_FALSE(index.find_dir("C:\\A"));
    pc::SearchQuery q;
    q.inside = *index.find_dir("C:\\B");
    q.text = "a.txt";
    EXPECT_EQ(index.search(q).total, 1u);
}

TEST_F(LiveIndex, ChangesInsideTheAppsOwnFolderAreIgnored) {
    const auto changes = apply({update(22, rec.file(18, u"log.txt", 9'000'000))}, "C:\\Panopticontrol");
    EXPECT_TRUE(changes.empty());
    EXPECT_EQ(allocated("C:\\Panopticontrol"), 4096u);
}

TEST_F(LiveIndex, ASecondHardLinkIsListedButCountedOnce) {
    auto r = rec.file(16, u"a.txt", 1000);
    rec.add_name(r, 17, 1, u"link.txt");
    apply({update(20, r)});
    EXPECT_EQ(found("link").size(), 1u);
    EXPECT_EQ(files("C:"), 3u);
    EXPECT_EQ(allocated("C:\\A") + allocated("C:\\B"), 4096u + 8192u);
}

TEST_F(LiveIndex, AParentWithTheWrongSequenceIsOrphaned) {
    apply({update(32, rec.file(16, u"stale.txt", 10, 1, /*parent_sequence*/ 9))});
    EXPECT_EQ(found("stale"), std::vector<std::string>{"C:\\<orphaned>\\stale.txt"});
}

TEST(IndexUpdateFrom, TakesSizesFromExtensionRecords) {
    Records rec;
    auto base = rec.file(16, u"big.iso", 0);
    base.has_data = false;  // the data attribute lives in an extension record
    pc::ParsedRecord ext;
    ext.in_use = true;
    ext.base = {40, 1};
    ext.has_data = true;
    ext.data_size = 3'000'000;
    ext.data_allocated = 3'002'368;
    const std::vector<pc::ParsedRecord> exts{ext};
    const auto u = pc::index_update_from(40, base, exts);
    EXPECT_EQ(u.size, 3'000'000u);
    EXPECT_EQ(u.allocated, 3'002'368u);
    ASSERT_EQ(u.names.size(), 1u);
    EXPECT_EQ(u.names[0].name, "big.iso");
}

}  // namespace
