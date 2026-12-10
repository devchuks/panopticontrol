#include "core/self_check.h"

#include "core/paths.h"
#include "platform/platform.h"

#include <memory>
#include <new>

namespace pc {

SelfCheck::SelfCheck(Sampler sampler, BudgetJudge judge, std::chrono::milliseconds interval,
                     OverBudget on_over_budget, RotatingLog& log)
    : sampler_(std::move(sampler)),
      judge_(judge),
      interval_(interval),
      on_over_budget_(std::move(on_over_budget)),
      log_(log) {}

SelfCheck::~SelfCheck() {
    stop();
}

void SelfCheck::start() {
    if (!thread_.joinable()) {
        thread_ = std::jthread([this](std::stop_token st) { run(st); });
    }
}

void SelfCheck::stop() {
    if (thread_.joinable()) {
        thread_.request_stop();  // wakes the wait in run() at once
        thread_.join();
    }
}

Verdict SelfCheck::check_once() {
    const Usage usage = sampler_();
    Verdict verdict;
    bool report_now = false;
    {
        std::lock_guard lock(mutex_);
        verdict = judge_.judge(usage);
        report_now = verdict.stop && !reported_;  // report once; the caller shuts down
        reported_ = reported_ || verdict.stop;
    }
    for (const Violation& v : verdict.warnings) {
        log_.warn("self-check: " + describe(v));
    }
    for (const Violation& v : verdict.reasons) {
        log_.error("self-check: over budget, stopping: " + describe(v));
    }
    if (report_now) {
        on_over_budget_(verdict);
    }
    return verdict;
}

void SelfCheck::run(std::stop_token stop) {
    try {
        while (!stop.stop_requested()) {
            check_once();
            // Sleep for one interval, but wake immediately if stop is requested.
            std::unique_lock lock(mutex_);
            cv_.wait_for(lock, stop, interval_, [] { return false; });
        }
    } catch (const std::bad_alloc&) {
        // The Job Object refused memory. Report it the same way as any other overrun.
        bool report_now = false;
        {
            std::lock_guard lock(mutex_);
            report_now = !reported_;
            reported_ = true;
        }
        try {
            log_.error("self-check: memory allocation refused (Job Object memory cap)");
        } catch (...) {
            // Logging can fail when memory is gone; stopping matters more.
        }
        if (report_now) {
            Verdict v;
            v.stop = true;
            on_over_budget_(v);
        }
    }
}

SelfCheck::Sampler make_process_sampler(const DataDir& data_dir,
                                       std::function<std::uint64_t()> file_index_bytes) {
    struct State {
        std::filesystem::path root;
        std::uint64_t last_cpu_100ns = 0;
        std::chrono::steady_clock::time_point last_time{};
        bool has_last = false;
    };
    auto state = std::make_shared<State>();
    state->root = data_dir.root();

    return [state, file_index_bytes]() {
        const platform::ProcessSample s = platform::sample_own_process();
        const auto now = std::chrono::steady_clock::now();

        Usage u;
        u.private_bytes = s.private_bytes;
        u.handles = s.handles;
        u.threads = s.threads;
        u.data_dir_bytes = folder_size(state->root);
        if (file_index_bytes) u.file_index_bytes = file_index_bytes();

        if (state->has_last) {
            // CPU % = CPU time used / (wall time x number of logical CPUs).
            const double wall_100ns =
                std::chrono::duration<double, std::ratio<1, 10'000'000>>(now - state->last_time)
                    .count();
            const double used = static_cast<double>(s.cpu_time_100ns - state->last_cpu_100ns);
            if (wall_100ns > 0) {
                u.cpu_percent = 100.0 * used / (wall_100ns * platform::logical_cpu_count());
            }
        }
        state->last_cpu_100ns = s.cpu_time_100ns;
        state->last_time = now;
        state->has_last = true;
        return u;
    };
}

}  // namespace pc
