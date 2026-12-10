#include "core/reading_loop.h"
#include "fakes/fake_system_source.h"

#ifdef _WIN32
#include "platform/windows_source.h"
#endif

#include <gtest/gtest.h>

#include <chrono>
#include <utility>

using namespace std::chrono_literals;
using pc::AdapterCounters;
using pc::CpuTimes;
using pc::Metric;
using pc::RawReadings;

namespace {

RawReadings sample_at(std::chrono::seconds time, CpuTimes cpu,
                      std::vector<AdapterCounters> adapters) {
    RawReadings sample;
    sample.captured_at = std::chrono::steady_clock::time_point(time);
    sample.wall_time = std::chrono::system_clock::time_point(time);
    sample.cpu = cpu;
    sample.adapters = std::move(adapters);
    return sample;
}

}  // namespace

TEST(ReadingLoop, FirstCountersAreUnavailableAndRatesUseActualElapsedTime) {
    pc::test::FakeSystemSource source({
        sample_at(0s, {20, 60, 20}, {{1, "Ethernet", 10, 20}}),
        sample_at(8s, {30, 80, 40}, {{1, "Ethernet", 810, 420}}),
    });
    pc::ReadingLoop loop(source);

    const auto first = loop.poll().current;
    EXPECT_FALSE(first.cpu_percent);
    EXPECT_FALSE(first.receive_bytes_per_second);
    const auto next = loop.poll().current;
    ASSERT_TRUE(next.cpu_percent);
    EXPECT_DOUBLE_EQ(*next.cpu_percent, 75);
    ASSERT_TRUE(next.receive_bytes_per_second);
    EXPECT_DOUBLE_EQ(*next.receive_bytes_per_second, 100);
    ASSERT_TRUE(next.send_bytes_per_second);
    EXPECT_DOUBLE_EQ(*next.send_bytes_per_second, 50);
}

TEST(ReadingLoop, ResetsAndReconnectedAdaptersNeedFreshBaselines) {
    pc::test::FakeSystemSource source({
        sample_at(0s, {20, 60, 20}, {{1, "Wi-Fi", 100, 100}}),
        sample_at(5s, {0, 1, 1}, {{1, "Wi-Fi", 10, 10}}),
        sample_at(10s, {2, 3, 3}, {{1, "Wi-Fi", 10, 10}}),
        sample_at(15s, {2, 5, 5}, {}),
        sample_at(20s, {4, 7, 7}, {{1, "Wi-Fi", 1000, 2000}}),
        sample_at(25s, {4, 9, 9}, {{1, "Wi-Fi", 1015, 2025}}),
    });
    pc::ReadingLoop loop(source);

    loop.poll();
    const auto reset = loop.poll().current;
    EXPECT_FALSE(reset.cpu_percent);
    EXPECT_FALSE(reset.receive_bytes_per_second);
    const auto no_traffic = loop.poll().current;
    ASSERT_TRUE(no_traffic.receive_bytes_per_second);
    EXPECT_DOUBLE_EQ(*no_traffic.receive_bytes_per_second, 0);
    EXPECT_FALSE(loop.poll().current.receive_bytes_per_second);
    EXPECT_FALSE(loop.poll().current.receive_bytes_per_second);
    EXPECT_EQ(loop.poll().current.receive_bytes_per_second, 3);
}

TEST(ReadingLoop, MissingMetricsAndMissedMinutesDoNotBecomeZeros) {
    auto first = sample_at(50s, {}, {});
    first.battery_percent = 40;
    auto second = sample_at(55s, {}, {});
    auto third = sample_at(180s, {}, {});
    third.battery_percent = 70;
    pc::test::FakeSystemSource source({first, second, third});
    pc::ReadingLoop loop(source);

    EXPECT_FALSE(loop.poll().completed);
    EXPECT_FALSE(loop.poll().completed);
    const auto rolled = loop.poll().completed;
    ASSERT_TRUE(rolled);
    EXPECT_EQ(rolled->start, 0);
    EXPECT_EQ(rolled->metrics[pc::metric_index(Metric::battery)].count, 1);
    EXPECT_DOUBLE_EQ(rolled->metrics[pc::metric_index(Metric::battery)].sum, 40);
    EXPECT_EQ(rolled->metrics[pc::metric_index(Metric::cpu)].count, 0);

    const auto final_bucket = loop.flush();
    ASSERT_TRUE(final_bucket);
    EXPECT_EQ(final_bucket->start, 180);
    EXPECT_EQ(final_bucket->metrics[pc::metric_index(Metric::battery)].count, 1);
    EXPECT_FALSE(loop.flush());
}

#ifdef _WIN32
TEST(WindowsSource, ReadsSystemMemoryAndInventoryWithoutAssumingBatteryOrNetwork) {
    pc::WindowsSource source;
    const auto sample = source.sample();
    const auto info = source.system_info();
    ASSERT_TRUE(sample.memory);
    ASSERT_TRUE(info.memory);
    EXPECT_GT(info.logical_cpus, 0u);
    EXPECT_EQ(sample.memory->total, info.memory->total);
    EXPECT_LE(sample.memory->used, sample.memory->total);
    if (info.logical_cpus <= 64) {
        EXPECT_TRUE(sample.cpu);
    }
    if (sample.battery_percent) {
        EXPECT_LE(*sample.battery_percent, 100u);
    }
}
#endif
