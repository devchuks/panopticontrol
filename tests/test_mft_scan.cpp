// A whole fake drive: a small folder tree split across a fragmented MFT, with the awkward cases
// real drives have (hard links, 8.3 names, compressed files, extension records, orphans,
// reused records, damaged records).

#include "core/mft_scan.h"
#include "fakes/mft_builder.h"

#include <gtest/gtest.h>

#include <map>

namespace {

using pc::test::RecordBuilder;
constexpr std::uint64_t MB = 1 << 20;
constexpr std::uint64_t GB = 1ull << 30;
constexpr std::uint64_t day0 = 133'500'000'000'000'000ull;  // a FILETIME in 2024

std::vector<std::vector<std::byte>> fake_records() {
    std::map<std::uint64_t, std::vector<std::byte>> r;
    r[0] = RecordBuilder(1).standard_info(pc::attr::hidden | pc::attr::system, day0)
               .file_name(5, 5, u"$MFT").nonresident_data(64 * MB, 64 * MB).build();
    r[5] = RecordBuilder(5, true).standard_info(0, day0).file_name(5, 5, u".").build();
    r[16] = RecordBuilder(1, true).standard_info(0, day0).file_name(5, 5, u"Users").build();
    r[17] = RecordBuilder(3, true).standard_info(0, day0).file_name(16, 1, u"me").build();
    r[18] = RecordBuilder(1).standard_info(0, day0).file_name(17, 3, u"notes.txt").resident_data(100).build();
    r[19] = RecordBuilder(1).standard_info(0, day0 + 10'000'000).file_name(17, 3, u"Video.MP4")
                .nonresident_data(10 * MB, 10 * MB).build();
    // Two hard links: counted once, in the folder of the first name.
    r[20] = RecordBuilder(1).standard_info(0, day0).file_name(17, 3, u"disk.iso")
                .file_name(16, 1, u"disk-link.iso").nonresident_data(GB, GB).build();
    // Short 8.3 name next to the long one: listed once.
    r[21] = RecordBuilder(1).standard_info(0, day0).file_name(17, 3, u"LONGFI~1.DOC", pc::NameSpace::dos)
                .file_name(17, 3, u"Long file name.docx").nonresident_data(40'000, 40'960).build();
    r[22] = RecordBuilder(1).standard_info(pc::attr::compressed, day0).file_name(17, 3, u"packed.log")
                .nonresident_data(MB, MB, u"", 0, 256 * 1024, 0x0001).build();
    r[23] = RecordBuilder(1).standard_info(pc::attr::sparse, day0).file_name(5, 5, u"wofsys.dll")
                .nonresident_data(500'000, 0, u"", 0, 0, 0x8000)
                .nonresident_data(200'000, 204'800, u"WofCompressedData").build();
    // Parent record 99 doesn't exist; parent 16 with the wrong sequence was reused.
    r[24] = RecordBuilder(1).file_name(99, 1, u"lost.txt").nonresident_data(8192, 8192).build();
    r[25] = RecordBuilder(1).file_name(16, 9, u"stale.txt").nonresident_data(4096, 4096).build();
    // Extension record (26) holds the data of record 27 and comes before it.
    r[26] = RecordBuilder(1, false, pc::test::file_ref(27, 4)).nonresident_data(5 * MB, 5 * MB).build();
    r[27] = RecordBuilder(4).standard_info(0, day0).file_name(17, 3, u"frag.bin").build();
    r[28] = RecordBuilder(2, false, 0, false).file_name(17, 3, u"deleted.txt").build();
    auto damaged = RecordBuilder(1).file_name(17, 3, u"broken.txt").build();
    damaged[1022] = std::byte{0x77};  // a torn write: the sector marker doesn't match
    r[29] = damaged;

    std::vector<std::vector<std::byte>> out(32);
    for (auto& [n, bytes] : r) out[n] = std::move(bytes);
    return out;
}

// 32 records = 8 clusters, stored in three pieces out of disk order.
std::vector<pc::DiskExtent> fragmented() { return {{300, 3}, {40, 2}, {1000, 3}}; }

pc::ScanOutcome scan(pc::test::FakeVolume& v, pc::ScanOptions options = {}, std::stop_token stop = {}) {
    options.chunk_bytes = 4096;  // several reads per extent
    return pc::scan_mft(v, options, stop);
}

std::optional<pc::EntryId> find(const pc::FileIndex& ix, std::string_view name) {
    pc::SearchQuery q;
    q.text = name;
    q.limit = 10;
    for (auto id : ix.search(q).entries) {
        if (ix.info(id).name == name) return id;
    }
    return std::nullopt;
}

}  // namespace

TEST(MftScan, ReadsAFragmentedTableIntoAFolderTree) {
    pc::test::FakeVolume volume(fake_records(), fragmented());
    std::vector<pc::ScanProgress> progress;
    auto out = pc::scan_mft(volume, {.chunk_bytes = 4096}, {}, [&](const pc::ScanProgress& p) { progress.push_back(p); });
    ASSERT_TRUE(out.index) << out.error;
    const auto& ix = *out.index;

    EXPECT_EQ(out.stats.records_total, 32u);
    EXPECT_EQ(out.stats.extents, 3u);
    EXPECT_EQ(out.stats.damaged, 1u);
    EXPECT_EQ(out.stats.extension_records, 1u);
    EXPECT_EQ(out.stats.records_in_use, 14u);
    ASSERT_FALSE(progress.empty());
    EXPECT_EQ(progress.back().records_done, 64u);  // two passes over 32 records
    EXPECT_EQ(out.stats.counted.names, 14u);  // includes the root's own "." (a slight overestimate)
    EXPECT_EQ(out.stats.counted.folders, 3u);
    EXPECT_GE(volume.reads, 8);

    const auto notes = find(ix, "notes.txt");
    ASSERT_TRUE(notes);
    EXPECT_EQ(ix.path(*notes), "C:\\Users\\me\\notes.txt");
    EXPECT_EQ(ix.info(*notes).size, 100u);
    EXPECT_EQ(ix.info(*notes).allocated, 0u);

    EXPECT_FALSE(find(ix, "LONGFI~1.DOC"));
    EXPECT_FALSE(find(ix, "deleted.txt"));
    EXPECT_FALSE(find(ix, "broken.txt"));

    // Hard link: both names listed with the size; only the first adds to folder totals.
    const auto link = find(ix, "disk-link.iso");
    ASSERT_TRUE(link);
    EXPECT_TRUE(ix.info(*link).extra_link);
    EXPECT_EQ(ix.info(*link).size, GB);
    EXPECT_FALSE(ix.info(*find(ix, "disk.iso")).extra_link);

    // Extension record merged into its base, though it came first.
    EXPECT_EQ(ix.info(*find(ix, "frag.bin")).size, 5 * MB);
    EXPECT_EQ(ix.info(*find(ix, "packed.log")).allocated, 256u * 1024);
    EXPECT_EQ(ix.info(*find(ix, "wofsys.dll")).allocated, 204'800u);
    EXPECT_EQ(ix.info(*find(ix, "Video.MP4")).modified, ix.info(*notes).modified + 1);

    // Orphans: missing parent, and a parent whose record was reused.
    for (auto name : {"lost.txt", "stale.txt"}) {
        const auto id = find(ix, name);
        ASSERT_TRUE(id) << name;
        EXPECT_EQ(ix.path(*id), std::string("C:\\<orphaned>\\") + name);
    }

    // Folder totals.
    const auto me = ix.find_dir("C:\\users\\ME");
    ASSERT_TRUE(me);
    const auto me_info = ix.dir_info(*me);
    const std::uint64_t me_alloc = 10 * MB + GB + 40'960 + 256 * 1024 + 5 * MB;
    EXPECT_EQ(me_info.allocated, me_alloc);
    EXPECT_EQ(me_info.files, 6u);
    EXPECT_EQ(ix.dir_info(*ix.find_dir("C:\\Users")).allocated, me_alloc);  // the extra link adds nothing
    const auto root = ix.dir_info(ix.root());
    EXPECT_EQ(root.allocated, me_alloc + 64 * MB + 204'800 + 8192 + 4096);
    EXPECT_EQ(root.files, 10u);
    EXPECT_EQ(ix.file_count(), 10u);
    EXPECT_EQ(ix.dir_path(ix.root()), "C:\\");

    // Children of the root, biggest first; the orphan folder appears because it holds files.
    const auto kids = ix.children(ix.root());
    ASSERT_EQ(kids.size(), 4u);
    EXPECT_EQ(ix.info(kids[0]).name, "Users");
    EXPECT_EQ(ix.info(kids[1]).name, "$MFT");
}

TEST(MftScan, HolesInTheTableAreSkippedButKeepRecordNumbers) {
    auto records = fake_records();
    // Records 8-11 sit in a hole (no clusters on disk), so the fake doesn't store them; none of
    // them is used, and the records after the hole must keep their numbers.
    pc::test::FakeVolume volume(records, {{300, 2}, {pc::DiskExtent::hole, 1}, {40, 2}, {1000, 3}});
    const auto out = scan(volume);
    ASSERT_TRUE(out.index) << out.error;
    EXPECT_EQ(out.index->path(*find(*out.index, "notes.txt")), "C:\\Users\\me\\notes.txt");
}

TEST(MftScan, StopsWhenCancelled) {
    pc::test::FakeVolume volume(fake_records(), fragmented());
    std::stop_source stop;
    stop.request_stop();
    const auto out = scan(volume, {}, stop.get_token());
    EXPECT_TRUE(out.cancelled);
    EXPECT_FALSE(out.index);
    EXPECT_EQ(volume.reads, 0);
}

TEST(MftScan, RefusesWhenTheIndexWouldNotFitInMemory) {
    pc::test::FakeVolume volume(fake_records(), fragmented());
    const auto out = scan(volume, {.max_index_bytes = 1000});
    EXPECT_FALSE(out.index);
    EXPECT_NE(out.error.find("memory"), std::string::npos);
    EXPECT_GT(out.stats.counted.names, 0u);  // it counted first, then refused before building
}

TEST(MftScan, ReportsReadErrorsAndUnsupportedLayouts) {
    pc::test::FakeVolume volume(fake_records(), fragmented());
    volume.fail_reads = true;
    auto out = scan(volume);
    EXPECT_FALSE(out.index);
    EXPECT_NE(out.error.find("fake read failed"), std::string::npos);

    pc::VolumeGeometry tiny_clusters;
    tiny_clusters.bytes_per_cluster = 512;  // smaller than a record: records could straddle pieces
    pc::test::FakeVolume odd(fake_records(), {{0, 64}}, tiny_clusters);
    out = scan(odd);
    EXPECT_FALSE(out.index);
    EXPECT_NE(out.error.find("not supported"), std::string::npos);
}
