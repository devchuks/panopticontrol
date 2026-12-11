// Search, filters, biggest files and space by type, on an index built straight from parsed
// records (no fake disk needed). Also a 1-million-name benchmark, off by default:
//   panopticontrol_tests --gtest_also_run_disabled_tests --gtest_filter=*Benchmark*

#include "core/file_index.h"
#include "core/file_types.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <random>
#include <string>

namespace {

constexpr std::uint64_t ft(std::uint32_t unix_seconds) {  // Unix seconds -> FILETIME
    return (std::uint64_t{unix_seconds} + 11'644'473'600ull) * 10'000'000ull;
}

class Tree {
public:
    Tree() : builder_("C:", 4096, 64) {
        add_dir(5, 5, u".");  // root
    }
    std::uint64_t add_dir(std::uint64_t parent, std::uint64_t number, std::u16string name) {
        pc::ParsedRecord r;
        r.in_use = r.is_directory = r.has_standard_info = true;
        r.sequence = 1;
        r.modified = ft(1'700'000'000);
        names_.push_back(std::move(name));
        r.names.push_back({{parent, 1}, names_.back(), pc::NameSpace::win32});
        builder_.add(number, r);
        return number;
    }
    void add_file(std::uint64_t parent, std::uint64_t number, std::u16string name, std::uint64_t size,
                  std::uint32_t modified = 1'700'000'000) {
        pc::ParsedRecord r;
        r.in_use = r.has_standard_info = r.has_data = true;
        r.sequence = 1;
        r.modified = ft(modified);
        r.data_size = size;
        r.data_allocated = (size + 4095) / 4096 * 4096;
        names_.push_back(std::move(name));
        r.names.push_back({{parent, 1}, names_.back(), pc::NameSpace::win32});
        builder_.add(number, r);
    }
    pc::FileIndex build() { return builder_.finish(); }

private:
    pc::FileIndexBuilder builder_;
    std::deque<std::u16string> names_;  // keeps the views valid
};

pc::FileIndex sample() {
    Tree t;
    t.add_dir(5, 16, u"Users");
    t.add_dir(16, 17, u"me");
    t.add_dir(17, 18, u"Videos");
    t.add_dir(17, 19, u"Documents");
    t.add_dir(5, 20, u"Windows");
    t.add_file(18, 30, u"holiday.mp4", 3'000'000'000, 1'690'000'000);
    t.add_file(18, 31, u"Holiday clip.MKV", 700'000'000, 1'710'000'000);
    t.add_file(19, 32, u"report.docx", 50'000);
    t.add_file(19, 33, u"Report final.pdf", 2'000'000, 1'720'000'000);
    t.add_file(17, 34, u"README", 900);
    t.add_file(20, 35, u"notepad.exe", 360'000);
    t.add_file(20, 36, u"holiday.dll", 10'000);
    return t.build();
}

std::vector<std::string> names(const pc::FileIndex& ix, const std::vector<pc::EntryId>& ids) {
    std::vector<std::string> out;
    for (auto id : ids) out.emplace_back(ix.info(id).name);
    return out;
}

using V = std::vector<std::string>;

}  // namespace

TEST(FileIndex, SearchIsCaseInsensitiveAndSortedByName) {
    const auto ix = sample();
    pc::SearchQuery q;
    q.text = "HOLIDAY";
    const auto r = ix.search(q);
    EXPECT_EQ(r.total, 3u);
    EXPECT_EQ(names(ix, r.entries), (V{"Holiday clip.MKV", "holiday.dll", "holiday.mp4"}));
}

TEST(FileIndex, SearchFilters) {
    const auto ix = sample();
    pc::SearchQuery q;
    q.text = "holiday";
    q.inside = ix.find_dir("C:\\Users");
    EXPECT_EQ(names(ix, ix.search(q).entries), (V{"Holiday clip.MKV", "holiday.mp4"}));

    q = {};
    q.extension = "mkv";
    EXPECT_EQ(names(ix, ix.search(q).entries), (V{"Holiday clip.MKV"}));

    q = {};
    q.min_size = 1'000'000;
    q.kind = pc::SearchKind::files;
    q.sort = pc::SortBy::size;
    q.descending = true;
    EXPECT_EQ(names(ix, ix.search(q).entries), (V{"holiday.mp4", "Holiday clip.MKV", "Report final.pdf"}));

    q = {};
    q.kind = pc::SearchKind::folders;
    q.text = "e";
    EXPECT_EQ(names(ix, ix.search(q).entries), (V{"Documents", "me", "Users", "Videos"}));

    q = {};
    q.modified_after = 1'700'000'001;
    q.sort = pc::SortBy::modified;
    EXPECT_EQ(names(ix, ix.search(q).entries), (V{"Holiday clip.MKV", "Report final.pdf"}));
}

TEST(FileIndex, SearchPagesAndCancels) {
    const auto ix = sample();
    pc::SearchQuery q;
    q.kind = pc::SearchKind::files;
    q.limit = 3;
    auto page1 = ix.search(q);
    q.offset = 3;
    auto page2 = ix.search(q);
    q.offset = 6;
    auto page3 = ix.search(q);
    EXPECT_EQ(page1.total, 7u);
    EXPECT_EQ(names(ix, page1.entries), (V{"Holiday clip.MKV", "holiday.dll", "holiday.mp4"}));
    EXPECT_EQ(names(ix, page2.entries), (V{"notepad.exe", "README", "Report final.pdf"}));
    EXPECT_EQ(names(ix, page3.entries), (V{"report.docx"}));

    std::stop_source stop;
    stop.request_stop();
    EXPECT_TRUE(ix.search(q, stop.get_token()).cancelled);
}

TEST(FileIndex, FolderTotalsChildrenAndBiggestFiles) {
    const auto ix = sample();
    const auto me = *ix.find_dir("c:/users/me");
    EXPECT_EQ(ix.dir_path(me), "C:\\Users\\me");
    EXPECT_EQ(ix.dir_info(me).files, 5u);
    EXPECT_EQ(ix.dir_info(me).size, 3'000'000'000ull + 700'000'000 + 50'000 + 2'000'000 + 900);
    EXPECT_EQ(names(ix, ix.children(me)), (V{"Videos", "Documents", "README"}));
    EXPECT_EQ(names(ix, ix.children(me, 1)), (V{"Videos"}));
    EXPECT_EQ(names(ix, ix.biggest_files(ix.root(), 2)), (V{"holiday.mp4", "Holiday clip.MKV"}));
    EXPECT_EQ(names(ix, ix.biggest_files(*ix.find_dir("C:\\Windows"), 5)), (V{"notepad.exe", "holiday.dll"}));
    EXPECT_FALSE(ix.find_dir("C:\\Users\\nobody"));
    EXPECT_FALSE(ix.find_dir("C:\\Users\\me\\README"));  // a file, not a folder
}

TEST(FileIndex, SpaceByCategoryAndExtension) {
    const auto ix = sample();
    const auto cats = ix.space_by_category(ix.root());
    ASSERT_GE(cats.size(), 4u);
    EXPECT_EQ(cats[0].key, "Video");
    EXPECT_EQ(cats[0].files, 2u);
    EXPECT_EQ(cats[1].key, "Documents");
    EXPECT_EQ(cats[2].key, "Programs");
    const auto exts = ix.space_by_extension(*ix.find_dir("C:\\Users\\me"), 10);
    EXPECT_EQ(exts[0].key, "mp4");
    EXPECT_EQ(exts[1].key, "mkv");
    EXPECT_EQ(exts.back().key, "(none)");
}

TEST(FileTypes, ExtensionsAndCategories) {
    EXPECT_EQ(pc::extension_of("archive.tar.gz"), "gz");
    EXPECT_EQ(pc::extension_of(".gitignore"), "");
    EXPECT_EQ(pc::extension_of("README"), "");
    EXPECT_EQ(pc::extension_of("trailing."), "");
    EXPECT_EQ(pc::category_of("mp4"), "Video");
    EXPECT_EQ(pc::category_of("ts"), "Video");
    EXPECT_EQ(pc::category_of("dll"), "Programs");
    EXPECT_EQ(pc::category_of("xyz123"), "Other");
    EXPECT_EQ(pc::category_of(""), "No extension");
}

TEST(FileIndex, TextAndTimeConversion) {
    EXPECT_EQ(pc::to_utf8(u"caf\u00e9 \u65e5\u672c"), "caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac");
    EXPECT_EQ(pc::to_utf8(u"\U0001F600"), "\xf0\x9f\x98\x80");
    const char16_t lone[] = {u'a', 0xD800, u'b', 0};
    EXPECT_EQ(pc::to_utf8(lone), "a\xef\xbf\xbd" "b");
    EXPECT_EQ(pc::filetime_to_unix(ft(1'700'000'000)), 1'700'000'000u);
    EXPECT_EQ(pc::filetime_to_unix(0), 0u);
}

// One million generated names in ~40k folders: build time, memory per file, search time.
TEST(FileIndexBenchmark, DISABLED_OneMillionNames) {
    using Clock = std::chrono::steady_clock;
    constexpr std::uint64_t files = 1'000'000, folders = 40'000;
    const char* words[] = {"report", "photo", "setup", "System", "Microsoft", "data", "cache", "node_modules",
                           "index", "Windows", "driver", "update", "backup", "music", "video", "Program"};
    const char* exts[] = {"dll", "txt", "png", "json", "exe", "mp4", "js", "pdf", "log", "dat"};
    std::mt19937 rng(42);
    auto t0 = Clock::now();
    pc::FileIndexBuilder b("C:", 4096, files + folders + 16);
    std::deque<std::u16string> keep;
    auto name = [&](bool folder) {
        std::string s = std::string(words[rng() % 16]) + "_" + std::to_string(rng() % 100000);
        if (!folder) s += std::string(".") + exts[rng() % 10];
        return std::u16string(s.begin(), s.end());
    };
    pc::ParsedRecord r;
    r.in_use = r.has_standard_info = true;
    r.sequence = 1;
    r.modified = ft(1'700'000'000);
    r.is_directory = true;
    keep.push_back(u".");
    r.names = {{{5, 1}, keep.back(), pc::NameSpace::win32}};
    b.add(5, r);
    for (std::uint64_t d = 0; d < folders; ++d) {
        const std::uint64_t parent = d < 50 ? 5 : 16 + rng() % d;
        keep.push_back(name(true));
        r.names = {{{parent, 1}, keep.back(), pc::NameSpace::win32}};
        b.add(16 + d, r);
        if (keep.size() > 1000) keep.pop_front();  // the builder copies names: views only need to live during add()
    }
    r.is_directory = false;
    r.has_data = true;
    for (std::uint64_t f = 0; f < files; ++f) {
        keep.push_back(name(false));
        r.data_size = rng() % 50'000'000;
        r.data_allocated = (r.data_size + 4095) / 4096 * 4096;
        r.names = {{{16 + rng() % folders, 1}, keep.back(), pc::NameSpace::win32}};
        b.add(16 + folders + f, r);
        if (keep.size() > 1000) keep.pop_front();
    }
    const auto ix = b.finish();
    const double build_s = std::chrono::duration<double>(Clock::now() - t0).count();
    ASSERT_EQ(ix.file_count(), files);

    std::vector<double> times;
    for (auto text : {"report", "setup_1", "microsoft", "zzzz", "node", ".dll", "photo_99", "a", "windows_5",
                      "cache", "driver_12", "update", "backup_7", "music", "video_42", "program", "dat", "index",
                      "system_3", "x"}) {
        pc::SearchQuery q;
        q.text = text;
        q.limit = 200;
        const auto s0 = Clock::now();
        const auto res = ix.search(q);
        times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - s0).count());
        std::printf("[benchmark]   '%s': %zu matches, %.1f ms\n", text, res.total, times.back());
    }
    std::sort(times.begin(), times.end());
    const auto b0 = Clock::now();
    const auto big = ix.biggest_files(ix.root(), 100);
    const double biggest_ms = std::chrono::duration<double, std::milli>(Clock::now() - b0).count();
    const auto c0 = Clock::now();
    const auto cats = ix.space_by_category(ix.root());
    const double cats_ms = std::chrono::duration<double, std::milli>(Clock::now() - c0).count();
    std::printf("[benchmark] %llu files, %llu folders: build %.2f s, index %.1f MB (%.1f bytes/file)\n"
                "[benchmark] search median %.1f ms, max %.1f ms; biggest 100 %.1f ms; by category %.1f ms\n",
                static_cast<unsigned long long>(files), static_cast<unsigned long long>(folders), build_s,
                ix.memory_bytes() / 1048576.0, static_cast<double>(ix.memory_bytes()) / (files + folders),
                times[times.size() / 2], times.back(), biggest_ms, cats_ms);
    EXPECT_EQ(big.size(), 100u);
    EXPECT_FALSE(cats.empty());
}

// The drive changes between the counting pass and the build. A few more names than counted
// must not make the list grow by half (seen on a real drive: +40 MB).
TEST(FileIndexBuilder, NamesAddedAfterCountingFitInTheRoomLeft) {
    pc::IndexSizes sizes;
    sizes.slots = 200'000;
    sizes.names = 100'000;
    sizes.name_bytes = 100'000 * 10;
    sizes.folders = 1;
    pc::FileIndexBuilder builder("C:", 4096, sizes);
    std::deque<std::u16string> names;
    auto add = [&](std::uint64_t number, std::u16string name, bool dir) {
        pc::ParsedRecord r;
        r.in_use = r.has_standard_info = true;
        r.is_directory = dir;
        r.sequence = 1;
        names.push_back(std::move(name));
        r.names.push_back({{5, 1}, names.back(), pc::NameSpace::win32});
        builder.add(number, r);
    };
    add(5, u".", true);
    for (std::uint64_t i = 0; i < 100'500; ++i) {  // 500 more than counted
        auto n = std::to_string(1'000'000'000 + i);  // 10 characters
        add(16 + i, std::u16string(n.begin(), n.end()), false);
    }
    const auto index = builder.finish();
    EXPECT_EQ(index.file_count(), 100'500u);
    EXPECT_LT(index.memory_bytes(), pc::FileIndexBuilder::peak_bytes(sizes));
    EXPECT_LT(index.memory_bytes(), 7'200'000u);  // exact room: 6.7 MB (with sequences); growing by half: ~8 MB
}

