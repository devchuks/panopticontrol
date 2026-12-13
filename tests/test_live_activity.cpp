#include "core/live_activity.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <limits>

namespace {

pc::ProcessRow process(std::uint32_t pid, std::uint64_t started, const char* name) {
    pc::ProcessRow row;
    row.id = {pid, started};
    row.name = name;
    return row;
}

using pc::ActivityKind;

TEST(LiveActivity, CountsDirectionsAndDrainsEachInterval) {
    pc::LiveActivity activity;
    const std::array processes{process(41, 100, "sample")};
    activity.add(41, 110, ActivityKind::sent, 75);
    activity.add(41, 120, ActivityKind::received, 150);
    activity.add(41, 130, ActivityKind::read, 200);
    activity.add(41, 140, ActivityKind::written, 400);
    auto first = activity.take(processes);
    ASSERT_EQ(first.rows.size(), 1u);
    EXPECT_EQ(first.rows[0].counts.sent, 75u);
    EXPECT_EQ(first.rows[0].counts.received, 150u);
    EXPECT_EQ(first.rows[0].counts.read, 200u);
    EXPECT_EQ(first.rows[0].counts.written, 400u);
    EXPECT_FALSE(first.partial);
    EXPECT_TRUE(activity.take(processes).rows.empty());
}

TEST(LiveActivity, AReusedPidCannotInheritPreviousEvents) {
    pc::LiveActivity activity;
    const std::array processes{process(41, 200, "replacement")};
    activity.add(41, 190, ActivityKind::sent, 500);
    activity.add(41, 210, ActivityKind::sent, 5);
    auto mixed = activity.take(processes);
    EXPECT_TRUE(mixed.rows.empty());
    EXPECT_TRUE(mixed.partial);
    activity.add(41, 225, ActivityKind::sent, 7);
    auto current = activity.take(processes);
    ASSERT_EQ(current.rows.size(), 1u);
    EXPECT_EQ(current.rows[0].id.started, 200u);
    EXPECT_EQ(current.rows[0].counts.sent, 7u);
}

TEST(LiveActivity, LostEventsAndOverflowMarkTheIntervalPartial) {
    pc::LiveActivity activity;
    const std::array processes{process(42, 100, "sample")};
    activity.add(42, 110, ActivityKind::sent, std::numeric_limits<std::uint64_t>::max());
    activity.add(42, 115, ActivityKind::sent, 1);
    activity.add(42, 115, ActivityKind::read, 32);
    activity.lost();
    auto report = activity.take(processes);
    ASSERT_EQ(report.rows.size(), 1u);
    EXPECT_EQ(report.rows[0].counts.sent, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(report.rows[0].counts.read, 0u);
    EXPECT_TRUE(report.partial);
    EXPECT_FALSE(activity.take(processes).partial);
}

TEST(LiveActivity, OverflowDoesNotGrowTheProcessMap) {
    pc::LiveActivity activity;
    for (std::uint32_t pid = 1; pid <= pc::live_process_limit + 1; ++pid) {
        activity.add(pid, 110, ActivityKind::sent, 1);
    }
    const std::array processes{process(1, 100, "included"),
                               process(pc::live_process_limit + 1, 100, "overflow")};
    auto report = activity.take(processes);
    ASSERT_EQ(report.rows.size(), 1u);
    EXPECT_EQ(report.rows[0].id.pid, 1u);
    EXPECT_TRUE(report.partial);
}

TEST(LiveActivity, CappedSampleKeepsEachAdaptersBusiestProcessAndTopIo) {
    pc::LiveActivity activity;
    pc::ProcessGpuUse gpu;
    gpu.adapters = {"first", "second"};
    std::vector<pc::ProcessRow> processes;
    for (std::uint32_t pid = 1; pid <= pc::live_row_limit; ++pid) {
        processes.push_back(process(pid, 100, "io"));
    }
    processes.push_back(process(501, 100, "renderer"));
    processes.push_back(process(502, 100, "encoder"));
    processes.push_back(process(503, 100, "idle"));
    gpu.by_pid[501] = {85.0, 2.0};
    gpu.by_pid[502] = {0.0, 62.0};
    gpu.by_pid[503] = {0.0, 0.0};

    (void)activity.take(processes, &gpu);
    for (std::uint32_t pid = 1; pid <= pc::live_row_limit; ++pid) {
        activity.add(pid, 120, ActivityKind::sent, pid);
    }
    const auto sample = activity.take(processes, &gpu);
    ASSERT_EQ(sample.rows.size(), pc::live_row_limit);
    EXPECT_TRUE(sample.partial);
    const auto contains = [&](std::uint32_t pid) {
        return std::any_of(sample.rows.begin(), sample.rows.end(),
                           [pid](const auto& row) { return row.id.pid == pid; });
    };
    EXPECT_TRUE(contains(501));
    EXPECT_TRUE(contains(502));
    EXPECT_TRUE(contains(pc::live_row_limit));
    EXPECT_FALSE(contains(503));
}

TEST(LiveActivity, DiskTrafficCannotHideTheBusiestUploadDownloadOrCombinedNetworkUser) {
    pc::LiveActivity activity;
    std::vector<pc::ProcessRow> processes;
    for (std::uint32_t pid = 1; pid <= pc::live_row_limit; ++pid) {
        processes.push_back(process(pid, 100, "disk"));
        activity.add(pid, 120, ActivityKind::written, 10000 + pid);
    }
    processes.push_back(process(501, 100, "uploader"));
    processes.push_back(process(502, 100, "downloader"));
    processes.push_back(process(503, 100, "both"));
    activity.add(501, 120, ActivityKind::sent, 800);
    activity.add(502, 120, ActivityKind::received, 900);
    activity.add(503, 120, ActivityKind::sent, 600);
    activity.add(503, 120, ActivityKind::received, 600);

    const auto sample = activity.take(processes);
    ASSERT_EQ(sample.rows.size(), pc::live_row_limit);
    EXPECT_TRUE(sample.partial);
    for (const auto pid : {501u, 502u, 503u, static_cast<std::uint32_t>(pc::live_row_limit)}) {
        EXPECT_TRUE(std::any_of(sample.rows.begin(), sample.rows.end(),
                                [pid](const auto& row) { return row.id.pid == pid; })) << pid;
    }
    EXPECT_TRUE(activity.take(processes).rows.empty());
}

TEST(LiveActivity, FileWatchReportsOnlyMatchedSuccessfulWrites) {
    pc::LiveActivity activity;
    const std::array processes{process(42, 100, "writer")};
    activity.begin_watch();
    activity.file_name(10, true);
    activity.file_name(11, false);
    activity.file_write(10, 1000, 42, 120);
    activity.file_write(11, 1001, 42, 120);
    activity.file_write(10, 1002, 42, 120);
    activity.file_complete(1000, 125, false);
    activity.file_complete(1001, 125, true);
    EXPECT_TRUE(activity.take(processes).writers.empty());
    activity.file_complete(1002, 126, true);
    auto report = activity.take(processes);
    ASSERT_EQ(report.writers.size(), 1u);
    EXPECT_EQ(report.writers[0].name, "writer");
    EXPECT_EQ(report.writers[0].writes, 1u);
    activity.end_watch();
    activity.file_write(10, 1003, 42, 130);
    activity.file_complete(1003, 131, true);
    EXPECT_EQ(activity.take(processes).writers[0].writes, 1u);
    activity.begin_watch();
    EXPECT_TRUE(activity.take(processes).writers.empty());
}

TEST(LiveActivity, ExpiresUnmatchedOperationsAndDoesNotGuessAfterNameReuse) {
    pc::LiveActivity activity;
    const std::array processes{process(42, 100, "writer")};
    activity.begin_watch();
    activity.file_name(10, true);
    activity.file_write(10, 1000, 42, 120);
    activity.file_name(10, false);
    activity.file_write(10, 1001, 42, 120);
    activity.file_complete(1000, 120 + 60'000'000, true);
    activity.file_complete(1001, 125, true);
    EXPECT_TRUE(activity.take(processes).writers.empty());
}

}  // namespace
