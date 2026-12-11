#include "core/history_store.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <stdexcept>

using nlohmann::json;


namespace {

namespace fs = std::filesystem;

struct HistoryTest : testing::Test {
    fs::path path() const {
        const auto* info = testing::UnitTest::GetInstance()->current_test_info();
        return fs::path(PANOPTICONTROL_TEST_DATA_DIR) / info->name() / "history.sqlite3";
    }

    void SetUp() override {
        fs::remove_all(path().parent_path());
        fs::create_directories(path().parent_path());
    }
};

constexpr std::int64_t day = 86400;

pc::HealthEvent fake_event(const std::string& key, std::int64_t at) {
    return {at, key, "error", "Fixture Provider", 42, "Local fixture", {}, json::object()};
}

pc::MinuteBucket cpu_minute(const std::int64_t at, const double sum, const std::int64_t count) {
    pc::MinuteBucket bucket{at, {}};
    bucket.metrics[pc::metric_index(pc::Metric::cpu)] = {sum, count};
    return bucket;
}

}  // namespace

TEST_F(HistoryTest, HealthReplayKeepsOneEventAndPersistsItsSourcePosition) {
    {
        pc::HistoryStore history(path());
        history.append(cpu_minute(120, 99, 9));
        history.import_health({"system", "ready", 200, "first", json::array(), {fake_event("a", 120)}});
        history.import_health({"system", "ready", 210, "second", std::nullopt,
                               {fake_event("a", 120), fake_event("b", 120)}});
        history.import_health({"system", "unavailable", 215, std::nullopt, std::nullopt, {}});
    }
    pc::HistoryStore history(path());
    const auto source = history.health_source("system");
    EXPECT_EQ(source.cursor, "second");
    EXPECT_EQ(source.state, "unavailable");
    EXPECT_EQ(source.observed_at, 210);
    EXPECT_EQ(source.data, json::array());

    const auto page = history.health_events(0, 300, "", std::nullopt, 1);
    ASSERT_TRUE(page.next);
    ASSERT_EQ(page.records.size(), 1u);
    EXPECT_EQ(page.records[0].event.key, "b");
    const auto next = history.health_events(0, 300, "", page.next, 1);
    ASSERT_EQ(next.records.size(), 1u);
    EXPECT_EQ(next.records[0].event.key, "a");
    EXPECT_FALSE(next.next);
    EXPECT_EQ(history.read(pc::HistoryResolution::minute, 120, pc::Metric::cpu)->sum, 99);
}

TEST_F(HistoryTest, BookmarkSurvivesExpiryAndCanBeRetried) {
    std::int64_t id = 0;
    {
        pc::HistoryStore history(path());
        id = history.save_health_bookmark(200, "slowdown", "client-1").id;
        history.import_health({"system", "ready", 300, "first", std::nullopt, {fake_event("old", 100)}});
    }
    pc::HistoryStore history(path());
    EXPECT_EQ(history.save_health_bookmark(300, "retry", "client-1").id, id);
    const auto later = pc::health_retention_seconds + 400;
    history.import_health({"system", "ready", later, "latest", std::nullopt, {}});
    const auto page = history.health_events(0, 500, "", std::nullopt, 100);
    ASSERT_EQ(page.records.size(), 1u);
    EXPECT_EQ(page.records[0].event.kind, "bookmark");
    EXPECT_EQ(page.records[0].event.detail, "slowdown");
}

TEST_F(HistoryTest, InvalidHealthBatchCannotAdvanceCursorOrLeaveHalfItsRows) {
    pc::HistoryStore history(path());
    history.import_health({"system", "ready", 200, "first", std::nullopt, {fake_event("first", 200)}});
    auto invalid = fake_event("invalid", 220);
    invalid.kind = "not-a-kind";
    EXPECT_THROW(history.import_health({"system", "ready", 220, "later", std::nullopt,
                                        {fake_event("new", 220), invalid}}), std::invalid_argument);
    EXPECT_EQ(history.health_source("system").cursor, "first");
    EXPECT_EQ(history.health_counts(0, 300).at("error"), 1);
}

TEST_F(HistoryTest, RollupsWeightSamplesAtBothLevelsAndPreserveMissingMetrics) {
    pc::HistoryStore history(path());
    history.append(cpu_minute(0, 90, 1));
    history.append(cpu_minute(60, 90, 9));
    history.append(cpu_minute(3600, 180, 2));
    history.maintain(8 * day);

    const auto hour = history.read(pc::HistoryResolution::hour, 0, pc::Metric::cpu);
    ASSERT_TRUE(hour);
    EXPECT_EQ(hour->count, 10);
    EXPECT_DOUBLE_EQ(hour->sum / static_cast<double>(hour->count), 18);
    EXPECT_FALSE(history.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu));
    EXPECT_FALSE(history.read(pc::HistoryResolution::hour, 0, pc::Metric::battery));

    history.maintain(91 * day);
    history.maintain(91 * day);
    const auto daily = history.read(pc::HistoryResolution::day, 0, pc::Metric::cpu);
    ASSERT_TRUE(daily);
    EXPECT_EQ(daily->count, 12);
    EXPECT_DOUBLE_EQ(daily->sum / static_cast<double>(daily->count), 30);
    EXPECT_FALSE(history.read(pc::HistoryResolution::hour, 0, pc::Metric::cpu));
}

TEST_F(HistoryTest, APartialMinuteSurvivesReopeningAndMergesWithNewSamples) {
    {
        pc::HistoryStore history(path());
        history.append(cpu_minute(0, 10, 1));
    }
    pc::HistoryStore reopened(path());
    reopened.append(cpu_minute(0, 60, 2));
    const auto minute = reopened.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu);
    ASSERT_TRUE(minute);
    EXPECT_EQ(minute->count, 3);
    EXPECT_DOUBLE_EQ(minute->sum, 70);
}

TEST_F(HistoryTest, FastForwardPrunesOldestAndKeepsDatabaseAndJournalUnderTheCap) {
    const pc::HistoryLimits limits{32 * 1024, 64 * 1024};
    pc::HistoryStore history(path(), limits);

    constexpr int samples = 850;
    for (int i = 0; i < samples; ++i) {
        history.append(cpu_minute(i * 60, 50, 1));
        if (i % 30 == 0) {
            history.maintain(i * 60);
        }
        ASSERT_LE(pc::history_file_bytes(path()), limits.total_bytes());
    }

    EXPECT_FALSE(history.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu));
    EXPECT_TRUE(history.read(pc::HistoryResolution::minute, (samples - 1) * 60, pc::Metric::cpu));
    EXPECT_LE(pc::history_file_bytes(path()), limits.total_bytes());
}

TEST_F(HistoryTest, JournalLimitRollsBackAnUpdateToExistingHistory) {
    {
        pc::HistoryStore history(path());
        history.append(cpu_minute(0, 72, 1));
    }

    {
        const pc::HistoryLimits limits{190'000'000, 4096};
        pc::HistoryStore constrained(path(), limits);
        EXPECT_THROW(constrained.append(cpu_minute(0, 10, 1)), std::runtime_error);
        EXPECT_LE(pc::history_file_bytes(path()), limits.total_bytes());
    }

    pc::HistoryStore reopened(path());
    const auto row = reopened.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu);
    ASSERT_TRUE(row);
    EXPECT_EQ(row->count, 1);
    EXPECT_DOUBLE_EQ(row->sum, 72);
}

TEST_F(HistoryTest, AnOverCapFileIsRejectedAndExistingHistoryRemainsReadable) {
    {
        pc::HistoryStore history(path());
        history.append(cpu_minute(0, 72, 1));
    }
    const auto size_before = fs::file_size(path());
    ASSERT_GT(size_before, 4096u);
    EXPECT_THROW(pc::HistoryStore(path(), pc::HistoryLimits{4096, 64 * 1024}), std::runtime_error);
    EXPECT_EQ(fs::file_size(path()), size_before);

    pc::HistoryStore reopened(path());
    const auto row = reopened.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu);
    ASSERT_TRUE(row);
    EXPECT_DOUBLE_EQ(row->sum, 72);
}

TEST_F(HistoryTest, ProcessHistoryKeepsAtMostTwentyLeadersEvenAfterReopening) {
    {
        pc::HistoryStore history(path());
        history.append(cpu_minute(0, 50, 1));
        pc::ProcessMinute first{0, {}};
        for (unsigned pid = 1; pid <= 20; ++pid) {
            first.leaders.push_back({{pid, 100}, "program", static_cast<double>(pid), {}});
        }
        history.append_processes(first);
    }

    pc::HistoryStore history(path());
    pc::ProcessMinute second{0, {}};
    for (unsigned pid = 21; pid <= 40; ++pid) {
        second.leaders.push_back({{pid, 100}, "program", {}, pid * 1024ull});
    }
    history.append_processes(second);

    const auto recent = history.recent_process_minutes();
    ASSERT_EQ(recent.size(), 1u);
    EXPECT_EQ(recent[0].start, 0);
    EXPECT_EQ(recent[0].leaders.size(), 20u);
    EXPECT_TRUE(history.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu));
}

TEST_F(HistoryTest, ProcessDetailsExpireAfterSevenDays) {
    pc::HistoryStore history(path());
    history.append_processes({0, {{{12, 50}, "old", 90, 4096}}});
    history.append_processes({7 * day, {{{12, 60}, "current", 2, 4096}}});
    history.maintain(7 * day + 60);

    const auto recent = history.recent_process_minutes();
    ASSERT_EQ(recent.size(), 1u);
    EXPECT_EQ(recent[0].start, 7 * day);
    ASSERT_EQ(recent[0].leaders.size(), 1u);
    EXPECT_EQ(recent[0].leaders[0].name, "current");
}

namespace {

pc::SensorMinute sensor_minute(std::int64_t at, std::initializer_list<std::pair<const char*, pc::SensorTotal>> rows) {
    pc::SensorMinute minute{at, {}};
    for (const auto& [series, total] : rows) {
        minute.series[series] = total;
    }
    return minute;
}

}  // namespace

TEST_F(HistoryTest, SensorHistoryKeepsLowsAndPeaksThroughMergesAndRollUps) {
    pc::HistoryStore history(path());
    history.append_sensors(sensor_minute(0, {{"/cpu/t0", {100, 2, 40, 60}}}));
    history.append_sensors(sensor_minute(60, {{"/cpu/t0", {90, 2, 44, 46}}, {"/gpu/t0", {70, 1, 70, 70}}}));
    // A restart in the same minute merges with the row already saved.
    history.append_sensors(sensor_minute(60, {{"/cpu/t0", {50, 1, 50, 50}}}));

    auto points = history.sensor_history(0, 120, 60);
    ASSERT_EQ(points.size(), 3u);
    EXPECT_EQ(points[1].series, "/cpu/t0");
    EXPECT_EQ(points[1].start, 60);
    EXPECT_EQ(points[1].total.count, 3);
    EXPECT_DOUBLE_EQ(points[1].total.min, 44);
    EXPECT_DOUBLE_EQ(points[1].total.max, 50);
    EXPECT_EQ(points[2].series, "/gpu/t0");

    points = history.sensor_history(0, 120, 120);  // both minutes in one bucket
    ASSERT_EQ(points.size(), 2u);
    EXPECT_EQ(points[0].total.count, 5);
    EXPECT_DOUBLE_EQ(points[0].total.sum / 5, 48);
    EXPECT_DOUBLE_EQ(points[0].total.min, 40);
    EXPECT_DOUBLE_EQ(points[0].total.max, 60);

    history.maintain(8 * day);  // minutes become one hourly row
    points = history.sensor_history(1800, 3600, 60);  // the hour overlaps this range
    ASSERT_EQ(points.size(), 2u);
    EXPECT_EQ(points[0].start, 0);
    EXPECT_EQ(points[0].total.count, 5);
    EXPECT_DOUBLE_EQ(points[0].total.min, 40);
    EXPECT_DOUBLE_EQ(points[0].total.max, 60);
    EXPECT_TRUE(history.sensor_history(3600, 7200, 60).empty());

    history.maintain(91 * day);
    points = history.sensor_history(0, day, day);
    ASSERT_EQ(points.size(), 2u);
    EXPECT_DOUBLE_EQ(points[0].total.max, 60);
}

TEST_F(HistoryTest, SensorAndMetricHistoryShareTheCapWithoutEmptyingEachOther) {
    const pc::HistoryLimits limits{48 * 1024, 64 * 1024};
    pc::HistoryStore history(path(), limits);

    constexpr int samples = 900;
    for (int i = 0; i < samples; ++i) {
        history.append(cpu_minute(i * 60, 50, 1));
        history.append_sensors(sensor_minute(i * 60, {{"/amdcpu/0/temperature/2", {50, 1, 50, 50}},
                                                     {"/gpu-nvidia/0/temperature/0", {40, 1, 40, 40}}}));
        if (i % 30 == 0) {
            history.maintain(i * 60);
        }
        ASSERT_LE(pc::history_file_bytes(path()), limits.total_bytes());
    }

    const std::int64_t last = (samples - 1) * 60;
    EXPECT_TRUE(history.read(pc::HistoryResolution::minute, last, pc::Metric::cpu));
    EXPECT_EQ(history.sensor_history(last, last + 60, 60).size(), 2u);
    EXPECT_TRUE(history.sensor_history(0, 60, 60).empty());  // the oldest went first
    EXPECT_FALSE(history.read(pc::HistoryResolution::minute, 0, pc::Metric::cpu));
}
