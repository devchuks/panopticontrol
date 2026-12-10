// panopticontrol-service: batch 0 skeleton. Takes the single-instance lock, puts itself under
// its resource limits, prepares the data folder, runs the self-check, and waits for Ctrl+C.
// No PC features yet. It is a normal program you start and close yourself (not a Windows service).

#include "core/budget.h"
#include "core/exit_codes.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/self_check.h"
#include "core/stop_signal.h"
#include "platform/platform.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <new>
#include <string>

namespace {

constexpr std::uint64_t mib = 1024ull * 1024ull;

// Hard limits enforced by Windows (Job Object). Starting values, see docs/BUDGET.md.
constexpr pc::platform::JobLimits job_limits{
    150 * mib,  // private memory
    20,         // % of the whole machine's CPU: room for heavy jobs later, but no runaway loop
    true,       // below-normal priority
};

constexpr auto self_check_interval = std::chrono::seconds(60);

}  // namespace

int main() {
    using namespace pc;

    // 1. Only one copy. Checked before anything else, so a second copy touches nothing.
    auto instance_lock = platform::SingleInstanceLock::try_acquire("Panopticontrol.SingleInstance");
    if (!instance_lock) {
        std::fputs("Panopticontrol is already running.\n", stderr);
        return exit_code::already_running;
    }

    // 2. Resource limits, as early as possible so everything after this is covered.
    const platform::JobReport job = platform::apply_job_limits(job_limits);

    // 3. Ctrl+C / window close -> clean stop. Installed before any thread starts.
    StopSignal stop;
    StopSignal cleanup_done;
    platform::install_stop_handler([&] { stop.request(exit_code::ok); },
                                   [&] { cleanup_done.wait_for(std::chrono::seconds(4)); });

    int code = exit_code::ok;
    try {
        const DataDir data(default_data_dir());
        data.prepare();
        RotatingLog log(LogConfig{data.logs()});
        log.info("starting");

        if (!job.errors.empty()) {
            log.warn("resource limits: " + job.errors);
        }
#ifdef _WIN32
        if (!job.assigned || !job.memory_capped) {
            log.error("could not apply the memory limit; refusing to run without it");
            std::fputs("Could not apply resource limits. See the log.\n", stderr);
            cleanup_done.request(0);
            return exit_code::limits_failed;
        }
        log.info(std::string("limits on: memory 150 MB, cpu ") +
                 (job.cpu_capped ? "20%" : "not capped") + ", below-normal priority");
#endif

        SelfCheck self_check(
            make_process_sampler(data), BudgetJudge{}, self_check_interval,
            [&](const Verdict&) { stop.request(exit_code::over_budget); }, log);
        self_check.start();

        log.info("running");
        std::printf("Panopticontrol is running (data folder: %s). Press Ctrl+C to stop.\n",
                    data.root().string().c_str());

        code = stop.wait();
        self_check.stop();
        log.info("stopped with exit code " + std::to_string(code));
    } catch (const std::bad_alloc&) {
        // Windows refused memory: we hit the Job Object's hard cap.
        std::fputs("Stopped: over the memory limit.\n", stderr);
        code = exit_code::over_budget;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Error: %s\n", e.what());
        code = exit_code::error;
    }
    cleanup_done.request(0);
    return code;
}
