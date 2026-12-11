#include "core/network.h"

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
using pc::AdapterCounters;

pc::NetworkDay calendar(std::int64_t at) {
    if (at < 100) return {20261231, 202612, -86300, 100};
    return {20270101, 202701, 100, 86500};
}

TEST(NetworkUsage, UsesAnExactDeltaAndSplitsBytesAtMidnight) {
    pc::NetworkUsage usage(calendar);
    const std::vector<AdapterCounters> before{{1, "Wi-Fi", 10, 20, "guid"}};
    const auto monotonic = std::chrono::steady_clock::time_point{};
    EXPECT_TRUE(usage.sample(before, monotonic, 98).usage.empty());
    const std::vector<AdapterCounters> after{{1, "Wi-Fi", 23, 40, "guid"}};
    const auto result = usage.sample(after, monotonic + 5s, 103);
    ASSERT_TRUE(result.complete);
    ASSERT_EQ(result.usage.size(), 2u);
    EXPECT_EQ(result.usage[0].day, 20261231);
    EXPECT_EQ(result.usage[0].received, 5);
    EXPECT_EQ(result.usage[0].sent, 8);
    EXPECT_EQ(result.usage[0].observed_seconds, 2);
    EXPECT_EQ(result.usage[1].day, 20270101);
    EXPECT_EQ(result.usage[1].received, 8);
    EXPECT_EQ(result.usage[1].sent, 12);
    EXPECT_EQ(result.usage[1].observed_seconds, 3);
    EXPECT_EQ(result.rates[0].adapter, "guid");
    EXPECT_DOUBLE_EQ(*result.rates[0].received_per_second, 2.6);
}

TEST(NetworkUsage, EstablishesABaselineAfterAGapOrCounterReset) {
    pc::NetworkUsage usage(calendar);
    const auto monotonic = std::chrono::steady_clock::time_point{};
    std::vector<AdapterCounters> adapters{{1, "Wi-Fi", 100, 200, "guid"}};
    usage.sample(adapters, monotonic, 0);
    adapters[0].received = 3;
    auto result = usage.sample(adapters, monotonic + 5s, 5);
    ASSERT_FALSE(result.complete);
    EXPECT_FALSE(result.rates[0].received_per_second);
    EXPECT_TRUE(result.usage.empty());
    adapters[0].received = 10;
    ASSERT_EQ(usage.sample(adapters, monotonic + 10s, 10).usage[0].received, 7);
    adapters[0].received = 600;
    EXPECT_TRUE(usage.sample(adapters, monotonic + 40s, 40).usage.empty());
    adapters[0].received = 900;
    EXPECT_TRUE(usage.sample(adapters, monotonic + 45s, 38).usage.empty());
    usage.sample({}, monotonic + 50s, 43);
    EXPECT_TRUE(usage.sample(adapters, monotonic + 55s, 48).usage.empty());
}

TEST(NetworkUsage, TreatsAReusedAdapterIdAsADifferentAdapter) {
    pc::NetworkUsage usage(calendar);
    const auto monotonic = std::chrono::steady_clock::time_point{};
    const std::vector<AdapterCounters> old{{1, "Wi-Fi", 10, 20, "old"}};
    const std::vector<AdapterCounters> replacement{{1, "Wi-Fi", 30, 50, "new"}};
    usage.sample(old, monotonic, 0);
    const auto result = usage.sample(replacement, monotonic + 5s, 5);
    ASSERT_EQ(result.rates.size(), 1u);
    EXPECT_FALSE(result.complete);
    EXPECT_FALSE(result.rates[0].received_per_second);
    EXPECT_TRUE(result.usage.empty());
}

}  // namespace
