#include "core/paths.h"
#include "core/self_check.h"
#include "core/stop_signal.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;
using namespace pc;
using namespace std::chrono_literals;

namespace {

constexpr std::uint64_t mib = 1024ull * 1024ull;

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::path(PANOPTICONTROL_TEST_DATA_DIR) / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

Usage calm() {
    Usage u;
    u.private_bytes = 40 * mib;
    u.threads = 3;
    u.handles = 100;
    return u;
}

Usage over_memory() {
    Usage u = calm();
    u.private_bytes = 500 * mib;
    return u;
}

std::string read_all(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST(SelfCheck, OverBudgetIsReportedOnceAndLogged) {
    const fs::path dir = fresh_dir("selfcheck_once");
    RotatingLog log(LogConfig{dir});
    int reports = 0;
    SelfCheck check([] { return over_memory(); }, BudgetJudge{}, 1h,
                    [&](const Verdict&) { ++reports; }, log);

    EXPECT_TRUE(check.check_once().stop);
    EXPECT_TRUE(check.check_once().stop);
    EXPECT_EQ(reports, 1);  // the app is told once; it's already shutting down
    EXPECT_NE(read_all(log.file_path(0)).find("over budget, stopping: memory"), std::string::npos);
}

TEST(SelfCheck, CalmReadingsAreNotReported) {
    const fs::path dir = fresh_dir("selfcheck_calm");
    RotatingLog log(LogConfig{dir});
    int reports = 0;
    SelfCheck check([] { return calm(); }, BudgetJudge{}, 1h, [&](const Verdict&) { ++reports; },
                    log);
    for (int i = 0; i < 10; ++i) {
        EXPECT_FALSE(check.check_once().stop);
    }
    EXPECT_EQ(reports, 0);
}

TEST(SelfCheck, BackgroundThreadStopsTheAppWhenMemoryGrows) {
    // Memory is fine for 3 readings, then "leaks" over the limit.
    const fs::path dir = fresh_dir("selfcheck_thread");
    RotatingLog log(LogConfig{dir});
    std::atomic<int> readings{0};
    StopSignal app_stop;
    SelfCheck check([&] { return ++readings > 3 ? over_memory() : calm(); }, BudgetJudge{}, 5ms,
                    [&](const Verdict&) { app_stop.request(3); }, log);
    check.start();
    ASSERT_TRUE(app_stop.wait_for(5s));
    EXPECT_EQ(app_stop.wait(), 3);
    check.stop();
    EXPECT_GE(readings.load(), 4);
}

TEST(SelfCheck, StopWakesTheThreadAtOnce) {
    // With a one-hour interval, stop() must still return right away (no sleeping it out).
    const fs::path dir = fresh_dir("selfcheck_stop");
    RotatingLog log(LogConfig{dir});
    SelfCheck check([] { return calm(); }, BudgetJudge{}, 1h, [](const Verdict&) {}, log);
    check.start();
    std::this_thread::sleep_for(20ms);
    const auto t0 = std::chrono::steady_clock::now();
    check.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, 1s);
}

TEST(ProcessSampler, ReadsPlausibleNumbersForThisProcess) {
    const DataDir data(fresh_dir("selfcheck_sampler"));
    auto sample = make_process_sampler(data);
    const Usage first = sample();
    EXPECT_GT(first.private_bytes, 0u);
    EXPECT_GE(first.threads, 1u);
    EXPECT_GT(first.handles, 0u);
    EXPECT_EQ(first.cpu_percent, 0.0);  // no previous reading yet

    volatile double sink = 0;  // burn a little CPU so the second reading has something to measure
    for (int i = 0; i < 2'000'000; ++i) {
        sink = sink + i * 0.5;
    }
    const Usage second = sample();
    EXPECT_GE(second.cpu_percent, 0.0);
    EXPECT_LE(second.cpu_percent, 100.0);
}
