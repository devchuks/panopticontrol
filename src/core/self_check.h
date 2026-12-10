#pragma once

#include "core/budget.h"
#include "core/log.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace pc {

class DataDir;

// Watches the app's own resource use on one background thread.
// Every `interval` it takes a reading, asks the BudgetJudge, logs anything over its limit,
// and calls `on_over_budget` once if the app must stop. It never stops the process itself:
// the caller decides how to shut down cleanly.
class SelfCheck {
public:
    using Sampler = std::function<Usage()>;
    using OverBudget = std::function<void(const Verdict&)>;

    SelfCheck(Sampler sampler, BudgetJudge judge, std::chrono::milliseconds interval,
              OverBudget on_over_budget, RotatingLog& log);
    ~SelfCheck();  // stops the thread

    SelfCheck(const SelfCheck&) = delete;
    SelfCheck& operator=(const SelfCheck&) = delete;

    void start();
    void stop();

    // One reading + verdict, on the caller's thread. The thread uses this too; tests call it directly.
    Verdict check_once();

private:
    void run(std::stop_token stop);

    Sampler sampler_;
    BudgetJudge judge_;
    std::chrono::milliseconds interval_;
    OverBudget on_over_budget_;
    RotatingLog& log_;

    std::mutex mutex_;  // guards judge_ and the wait below
    std::condition_variable_any cv_;
    bool reported_ = false;
    std::jthread thread_;
};

// The real sampler: this process's memory, CPU %, handles and threads, plus the data folder size.
// CPU % is measured between one call and the next, so the first reading is 0.
// file_index_bytes: memory the file list holds now (optional; see Limits::max_file_index_bytes).
SelfCheck::Sampler make_process_sampler(const DataDir& data_dir,
                                       std::function<std::uint64_t()> file_index_bytes = {});

}  // namespace pc
