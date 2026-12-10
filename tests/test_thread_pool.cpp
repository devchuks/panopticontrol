#include "core/thread_pool.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>

using namespace std::chrono_literals;

TEST(ThreadPool, QueueIsBoundedWhileTheWorkerIsBusy) {
    pc::ThreadPool pool(1, 1);
    std::promise<void> started;
    std::promise<void> release;
    const auto may_finish = release.get_future();
    auto busy = pool.try_submit([&] {
        started.set_value();
        may_finish.wait();
    });
    const auto ready = started.get_future().wait_for(2s);
    auto queued = pool.try_submit([] {});
    const auto rejected = pool.try_submit([] {});
    release.set_value();

    EXPECT_EQ(ready, std::future_status::ready);
    ASSERT_TRUE(busy);
    ASSERT_TRUE(queued);
    EXPECT_FALSE(rejected);
    busy->get();
    queued->get();
}

TEST(ThreadPool, ClosingDrainsAcceptedJobsAndRejectsNewWork) {
    pc::ThreadPool pool(4, 8);
    std::atomic<int> calls{0};
    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(pool.try_submit([&] { ++calls; }));
    }
    pool.close();

    EXPECT_EQ(calls, 8);
    EXPECT_FALSE(pool.try_submit([] {}));
}

TEST(ThreadPool, ATaskFailureReachesItsCallerAndTheWorkerContinues) {
    pc::ThreadPool pool(1, 2);
    auto failed = pool.try_submit([] { throw std::runtime_error("task failed"); });
    auto next = pool.try_submit([] {});
    ASSERT_TRUE(failed);
    ASSERT_TRUE(next);
    EXPECT_THROW(failed->get(), std::runtime_error);
    EXPECT_NO_THROW(next->get());
}
