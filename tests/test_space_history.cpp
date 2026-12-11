#include "core/space_history.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace fs = std::filesystem;

namespace {

constexpr std::int64_t hour = 3600, day = 86400;
constexpr std::int64_t t0 = 1'765'000'800;  // a whole hour

class SpaceHistoryTest : public ::testing::Test {
protected:
    fs::path path() const {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        return fs::path(PANOPTICONTROL_TEST_DATA_DIR) / info->name() / "space.sqlite3";
    }
    void SetUp() override {
        fs::remove_all(path().parent_path());
        fs::create_directories(path().parent_path());
    }
};

TEST_F(SpaceHistoryTest, KeepsHourlyFolderTotalsAndTheLatestValueOfAnHour) {
    pc::SpaceHistory h(path());
    h.record_folders(t0, {{"C:\\Users", 100, 4096, 1}, {"C:\\Windows", 50, 4096, 1}});
    h.record_folders(t0 + hour, {{"C:\\Users", 200, 8192, 2}});
    h.record_folders(t0 + hour, {{"C:\\Users", 300, 12288, 3}});  // same hour again: replaces
    const auto series = h.folder_series("C:\\Users", 0);
    ASSERT_EQ(series.size(), 2u);
    EXPECT_EQ(series[1].total.allocated, 12288u);

    std::int64_t at = 0;
    const auto then = h.folders_at(t0 + hour - 1, &at);
    EXPECT_EQ(at, t0);
    EXPECT_EQ(then.size(), 2u);
    EXPECT_EQ(h.folder_at("C:\\Windows", t0 + 5 * hour)->allocated, 4096u);
    EXPECT_FALSE(h.folder_at("C:\\Users", t0 - 1));
    EXPECT_TRUE(h.folders_at(t0 - 1).empty());
}

TEST_F(SpaceHistoryTest, BigFileEventsComeBackBiggestChangeFirst) {
    pc::SpaceHistory h(path());
    h.add_events({{t0, "C:\\a.iso", "new", 5'000, 5'000},
                  {t0 + 1, "C:\\old.zip", "deleted", 0, -9'000},
                  {t0 - day, "C:\\earlier.bin", "grew", 1, 1}});
    const auto events = h.events(t0 - 10, 10);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].path, "C:\\old.zip");
    EXPECT_EQ(events[1].kind, "new");
    const auto big = h.events(t0 - 10, 10, 6'000);
    ASSERT_EQ(big.size(), 1u);
    EXPECT_EQ(big[0].path, "C:\\old.zip");
}

TEST_F(SpaceHistoryTest, WatchedFoldersAndSavedSearchesSurviveARestart) {
    {
        pc::SpaceHistory h(path());
        h.watch("C:\\Users\\me\\Downloads", 1ull << 30, t0);
        h.watch("C:\\Temp", 0, t0);
        h.save_search("Big videos", R"({"text":"","extension":"mp4","min_size":1073741824})", t0);
        EXPECT_TRUE(h.unwatch("C:\\Temp"));
        EXPECT_FALSE(h.unwatch("C:\\Nope"));
    }
    pc::SpaceHistory reopened(path());
    const auto watches = reopened.watches();
    ASSERT_EQ(watches.size(), 1u);
    EXPECT_EQ(watches[0].path, "C:\\Users\\me\\Downloads");
    EXPECT_EQ(watches[0].alert_bytes, 1ull << 30);
    const auto searches = reopened.searches();
    ASSERT_EQ(searches.size(), 1u);
    EXPECT_EQ(searches[0].name, "Big videos");
    EXPECT_TRUE(reopened.delete_search("Big videos"));
    EXPECT_TRUE(reopened.searches().empty());
}

TEST_F(SpaceHistoryTest, OldHoursThinToOnePerDayAndVeryOldRowsGo) {
    pc::SpaceHistory h(path());
    const std::int64_t now = t0 + 500 * day;
    const std::int64_t old_day = now - 100 * day;  // past the hourly window, within the daily one
    for (int i = 0; i < 24; ++i) h.record_folders(old_day - old_day % day + i * hour, {{"C:\\", 1, 1, 1}});
    h.record_folders(now - 450 * day, {{"C:\\", 1, 1, 1}});  // past the daily window
    h.record_folders(now - hour, {{"C:\\", 1, 1, 1}});
    h.record_folders(now - 2 * hour, {{"C:\\", 1, 1, 1}});
    h.maintain(now);
    const auto series = h.folder_series("C:\\", 0);
    ASSERT_EQ(series.size(), 3u);  // one for the old day, two recent hours
    EXPECT_EQ(series[0].hour % day, 23 * hour);
}

TEST_F(SpaceHistoryTest, TypeTotalsOverTime) {
    pc::SpaceHistory h(path());
    h.record_types(t0, {{"Video", 10, 4096, 1}, {"Documents", 5, 4096, 1}});
    h.record_types(t0 + hour, {{"Video", 20, 8192, 2}});
    const auto series = h.type_series(t0);
    ASSERT_EQ(series.size(), 3u);
    EXPECT_EQ(series.back().total.key, "Video");
}

}  // namespace
