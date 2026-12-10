#include "platform/platform.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>

using pc::platform::SingleInstanceLock;

namespace {

// A name no running copy of the app uses, different on every test run.
std::string unique_name() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return "Panopticontrol.Test." + std::to_string(now);
}

}  // namespace

TEST(SingleInstanceLock, SecondCopyIsRefused) {
    const std::string name = unique_name();
    auto first = SingleInstanceLock::try_acquire(name);
    ASSERT_NE(first, nullptr);
    auto second = SingleInstanceLock::try_acquire(name);
    EXPECT_EQ(second, nullptr);
}

TEST(SingleInstanceLock, FreedWhenTheHolderGoesAway) {
    const std::string name = unique_name();
    auto first = SingleInstanceLock::try_acquire(name);
    ASSERT_NE(first, nullptr);
    first.reset();  // like the first copy exiting
    auto again = SingleInstanceLock::try_acquire(name);
    EXPECT_NE(again, nullptr);
}

TEST(SingleInstanceLock, DifferentNamesDontClash) {
    auto a = SingleInstanceLock::try_acquire(unique_name() + ".a");
    auto b = SingleInstanceLock::try_acquire(unique_name() + ".b");
    EXPECT_NE(a, nullptr);
    EXPECT_NE(b, nullptr);
}
