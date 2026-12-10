// Console collector. Set resource limits before starting the self-check and readings.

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
#include <string_view>

#ifdef _WIN32
#include "core/history_store.h"
#include "core/thread_pool.h"
#include "platform/windows_process_source.h"
#include "platform/windows_source.h"

#include <algorithm>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#endif

namespace {

constexpr std::uint64_t mib = 1024ull * 1024ull;

// Hard limits enforced by Windows (Job Object). Starting values, see docs/BUDGET.md.
constexpr pc::platform::JobLimits job_limits{
    150 * mib,  // private memory
    20,         // % of the whole machine's CPU: room for heavy jobs later, but no runaway loop
    true,       // below-normal priority
};

constexpr auto self_check_interval = std::chrono::seconds(60);

#ifdef _WIN32

std::string format_value(std::optional<double> value, const char* units) {
    if (!value) {
        return "unavailable";
    }
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << *value << units;
    return text.str();
}

void print_system_info(const pc::SystemInfo& info) {
    constexpr double gib = 1024.0 * 1024 * 1024;
    std::printf("CPU %s (%u logical CPUs)\n", info.cpu.empty() ? "unavailable" : info.cpu.c_str(),
                info.logical_cpus);
    if (info.memory) {
        std::printf("Usable RAM %.2f GiB\n", static_cast<double>(info.memory->total) / gib);
    }
    std::printf("BIOS %s\n", info.bios.empty() ? "unavailable" : info.bios.c_str());
    const auto print_devices = [](const char* label, const std::vector<std::string>& names) {
        for (const auto& name : names) {
            std::printf("%s %s\n", label, name.c_str());
        }
    };
    print_devices("Graphics", info.graphics);
    print_devices("Display", info.displays);
    print_devices("Audio", info.audio);
}

void print_reading(const pc::Reading& reading) {
    std::optional<double> memory_percent;
    if (reading.memory) {
        memory_percent = 100.0 * static_cast<double>(reading.memory->used) /
                         static_cast<double>(reading.memory->total);
    }
    std::printf("CPU %s | Memory %s | Battery %s | Network down %s, up %s\n",
                format_value(reading.cpu_percent, "%").c_str(),
                format_value(memory_percent, "%").c_str(),
                format_value(reading.battery_percent, "%").c_str(),
                format_value(reading.receive_bytes_per_second, " B/s").c_str(),
                format_value(reading.send_bytes_per_second, " B/s").c_str());
    for (const auto& adapter : reading.adapters) {
        std::printf("  %s down %s, up %s\n", adapter.name.c_str(),
                    format_value(adapter.receive_bytes_per_second, " B/s").c_str(),
                    format_value(adapter.send_bytes_per_second, " B/s").c_str());
    }
    std::fflush(stdout);
}

const char* signature_label(pc::SignatureStatus status) {
    switch (status) {
    case pc::SignatureStatus::pending: return "checking signature";
    case pc::SignatureStatus::signed_file: return "signed";
    case pc::SignatureStatus::unsigned_file: return "no signature found";
    case pc::SignatureStatus::unavailable: return "signature unavailable";
    }
    return "signature unavailable";
}

std::string process_ram(const pc::ProcessUsage& process) {
    const auto memory = process.ram_bytes
        ? std::optional<double>{static_cast<double>(*process.ram_bytes) / static_cast<double>(mib)}
        : std::nullopt;
    return format_value(memory, " MiB");
}

void print_processes(const pc::ProcessPoll& processes) {
    if (processes.tree.empty()) {
        std::puts("Process list unavailable.");
        return;
    }
    std::printf("\nRunning processes (%zu)\n", processes.tree.size());
    for (const auto& row : processes.tree) {
        const auto indent = static_cast<int>(2 * std::min(row.depth, std::size_t{12}));
        std::printf("%*s%u %s | CPU %s | RAM %s | %s", indent, "", row.id.pid,
                    row.name.c_str(), format_value(row.cpu_percent, "%").c_str(),
                    process_ram(row).c_str(), signature_label(row.signature.status));
        if (!row.signature.path.empty()) {
            std::printf(" | %s", row.signature.path.c_str());
        }
        std::puts("");
    }
    std::fflush(stdout);
}

void print_process_history(const std::vector<pc::ProcessMinute>& recent) {
    for (const auto& minute : recent) {
        const auto time = static_cast<std::time_t>(minute.start);
        std::tm local{};
        char stamp[24]{};
        if (localtime_s(&local, &time) == 0) {
            std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", &local);
        }
        std::printf("\nSaved CPU and RAM leaders %s\n", stamp);
        for (const auto& row : minute.leaders) {
            std::printf("  %u %s | CPU %s | RAM %s\n", row.id.pid, row.name.c_str(),
                        format_value(row.cpu_percent, "%").c_str(), process_ram(row).c_str());
        }
    }
}

void collect_readings(const pc::DataDir& data, pc::StopSignal& stop, pc::RotatingLog& log,
                      bool show_processes) {
    using namespace pc;
    using namespace std::chrono_literals;
    WindowsSource source;
    ReadingLoop readings(source);
    WindowsProcessSource process_source;
    ProcessMonitor processes(process_source);
    std::unique_ptr<HistoryStore> history;
    const auto history_unavailable = [&](const std::runtime_error& error) {
        log.warn(std::string("history unavailable: ") + error.what());
        std::fprintf(stderr, "History unavailable: %s\n", error.what());
    };
    try {
        history = std::make_unique<HistoryStore>(data.root() / "history.sqlite3");
        if (show_processes) {
            print_process_history(history->recent_process_minutes());
        }
    } catch (const std::runtime_error& error) {
        history_unavailable(error);
        history.reset();
    }

    const auto save = [&](const std::optional<MinuteBucket>& bucket,
                          const std::optional<ProcessMinute>& process_minute) {
        if (!history || (!bucket && !process_minute)) {
            return;
        }
        try {
            if (bucket) {
                history->append(*bucket);
            }
            if (process_minute) {
                history->append_processes(*process_minute);
            }
            const auto now = std::chrono::floor<std::chrono::seconds>(
                std::chrono::system_clock::now()).time_since_epoch().count();
            history->maintain(now);
        } catch (const std::runtime_error& error) {
            history_unavailable(error);
            history.reset();
        }
    };

    struct SignatureCheck {
        ProcessId id;
        std::future<ProcessSignature> result;
    };
    std::optional<SignatureCheck> checking;
    print_system_info(source.system_info());
    ThreadPool pool(4, 8);
    std::optional<std::future<void>> pending;
    while (!stop.requested()) {
        if (pending && pending->wait_for(0s) == std::future_status::ready) {
            pending->get();
            pending.reset();
        }
        if (!pending) {
            pending = pool.try_submit([&] {
                const auto result = readings.poll();
                if (checking && checking->result.wait_for(0s) == std::future_status::ready) {
                    processes.accept_signature(checking->id, checking->result.get());
                    checking.reset();
                }
                const auto process_result = processes.poll();
                print_reading(result.current);
                if (show_processes) {
                    print_processes(process_result);
                    if (!checking) {
                        if (const auto id = processes.next_signature()) {
                            auto task = std::make_shared<std::packaged_task<ProcessSignature()>>(
                                [&process_source, id = *id] { return process_source.signature(id); });
                            auto checked = task->get_future();
                            if (pool.try_submit([task] { (*task)(); })) {
                                checking.emplace(SignatureCheck{*id, std::move(checked)});
                            }
                        }
                    }
                }
                save(result.completed, process_result.completed);
            });
        }
        stop.wait_for(5s);
    }
    pool.close();
    if (pending) {
        pending->get();
    }
    save(readings.flush(), processes.flush());
}

#endif

}  // namespace

int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[]) {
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

#ifdef _WIN32
        const bool show_processes = argc > 1 && std::string_view(argv[1]) == "--processes";
        collect_readings(data, stop, log, show_processes);
#endif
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
