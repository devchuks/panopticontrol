#include "core/process_monitor.h"
#include "fakes/fake_process_source.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <string>

using namespace std::chrono_literals;

namespace {

pc::ProcessList snapshot(std::chrono::seconds time, std::initializer_list<pc::ProcessInput> items) {
    return {std::chrono::steady_clock::time_point(time),
            std::chrono::system_clock::time_point(time), items, 2};
}

}  // namespace

TEST(ProcessMonitor, AReusedIdGetsASeparateCpuBaseline) {
    pc::test::FakeProcessSource source({
        snapshot(0s, {{13, 0, "old", 10, 1'000'000, 1000, {}}}),
        snapshot(5s, {{13, 0, "old", 10, 26'000'000, 1200, {}}}),
        snapshot(10s, {{13, 0, "new", 20, 2'000'000, 1200, {}}}),
        snapshot(15s, {{13, 0, "new", 20, 22'000'000, 1500, {}}}),
    });
    pc::ProcessMonitor monitor(source);
    EXPECT_FALSE(monitor.poll().tree.at(0).cpu_percent);
    EXPECT_EQ(monitor.poll().tree.at(0).cpu_percent, 25.0);
    EXPECT_FALSE(monitor.poll().tree.at(0).cpu_percent);
    EXPECT_EQ(monitor.poll().tree.at(0).cpu_percent, 20.0);
}

TEST(ProcessMonitor, TreeLinksOnlyToAKnownOlderParent) {
    pc::test::FakeProcessSource source({
        snapshot(0s, {{1, 0, "parent", 30, 0, 100, {}}, {2, 1, "child", 40, 0, 100, {}},
                      {3, 1, "orphan", 10, 0, 100, {}}, {4, 1, "protected", {}, {}, {}, {}}}),
    });
    pc::ProcessMonitor monitor(source);
    const auto result = monitor.poll();
    ASSERT_EQ(result.tree.size(), 4u);
    EXPECT_EQ(result.tree[0].id.pid, 1u);
    EXPECT_EQ(result.tree[1].id.pid, 2u);
    EXPECT_EQ(result.tree[1].depth, 1u);
    EXPECT_EQ(result.tree[2].id.pid, 3u);
    EXPECT_EQ(result.tree[2].depth, 0u);
    EXPECT_FALSE(result.tree[3].ram_bytes);
    EXPECT_EQ(result.tree[3].signature.status, pc::SignatureStatus::unavailable);
}

TEST(ProcessMonitor, ResultFromAClosedProcessDoesNotReachItsReplacement) {
    pc::test::FakeProcessSource source({
        snapshot(0s, {{13, 0, "old", 10, 0, 100, {}}}),
        snapshot(5s, {{13, 0, "new", 20, 0, 100, {}}}),
        snapshot(10s, {{13, 0, "new", 20, 0, 100, {}}}),
    });
    pc::ProcessMonitor monitor(source);
    monitor.poll();
    const auto pending = monitor.next_signature();
    ASSERT_TRUE(pending);
    EXPECT_EQ(pending->started, 10u);

    monitor.poll();
    monitor.accept_signature(*pending, {pc::SignatureStatus::signed_file, "old.exe"});
    const auto replacement = monitor.poll().tree.at(0);
    EXPECT_EQ(replacement.name, "new");
    EXPECT_NE(replacement.signature.status, pc::SignatureStatus::signed_file);
    EXPECT_TRUE(replacement.signature.path.empty());
}

TEST(ProcessMonitor, MinuteKeepsAtMostTwentyDistinctCpuAndRamLeaders) {
    pc::ProcessList start = snapshot(5s, {});
    for (unsigned id = 1; id <= 30; ++id) {
        start.items.push_back({id, 0, "program " + std::to_string(id), 1, 0,
                               static_cast<std::uint64_t>(31 - id) * 1024, {}});
    }
    auto next = start;
    next.captured_at += 5s;
    next.wall_time += 5s;
    for (auto& entry : next.items) {
        entry.cpu_time = static_cast<std::uint64_t>(entry.pid) * 1'000'000;
    }
    pc::test::FakeProcessSource source({start, next, snapshot(60s, {})});
    pc::ProcessMonitor monitor(source);
    EXPECT_FALSE(monitor.poll().completed);
    EXPECT_FALSE(monitor.poll().completed);
    const auto result = monitor.poll();
    ASSERT_TRUE(result.completed);
    EXPECT_EQ(result.completed->start, 0);
    EXPECT_EQ(result.completed->leaders.size(), 20u);
    const auto includes = [&](unsigned process) {
        return std::any_of(result.completed->leaders.begin(), result.completed->leaders.end(),
                           [&](const auto& row) { return row.id.pid == process; });
    };
    EXPECT_TRUE(includes(1));
    EXPECT_TRUE(includes(30));
    EXPECT_FALSE(includes(15));
}
