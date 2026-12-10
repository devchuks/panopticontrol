#include "core/stop_signal.h"

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

using namespace std::chrono_literals;

TEST(StopSignal, WakeEndsTheWaitWithoutStopping) {
    pc::StopSignal signal;
    std::jthread waker([&] {
        std::this_thread::sleep_for(20ms);
        signal.wake();
    });
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(signal.wait_for(10s));                       // woke early, not a stop
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    EXPECT_FALSE(signal.requested());
}

TEST(StopSignal, WakeIsUsedUpByOneWait) {
    pc::StopSignal signal;
    signal.wake();
    EXPECT_FALSE(signal.wait_for(10s));  // returns at once: the wake was waiting
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(signal.wait_for(50ms));  // the next wait runs its full time
    EXPECT_GE(std::chrono::steady_clock::now() - start, 40ms);
}

TEST(StopSignal, StopStillWins) {
    pc::StopSignal signal;
    signal.wake();
    signal.request(3);
    EXPECT_TRUE(signal.wait_for(10s));
    EXPECT_EQ(signal.wait(), 3);
}
