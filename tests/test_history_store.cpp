#include "core/history_store.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <stdexcept>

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

pc::MinuteBucket cpu_minute(const std::int64_t at, const double sum, const std::int64_t count) {
    pc::MinuteBucket bucket{at, {}};
    bucket.metrics[pc::metric_index(pc::Metric::cpu)] = {sum, count};
    return bucket;
}

}  // namespace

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
