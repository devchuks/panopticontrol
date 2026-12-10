#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pc {

// What the app is using right now (one reading from the self-check).
struct Usage {
    std::uint64_t private_bytes = 0;   // memory only this process uses (what the Job Object caps)
    double cpu_percent = 0.0;          // share of the whole machine since the last reading, 0-100
    std::uint32_t handles = 0;         // open kernel handles (files, events, processes...)
    std::uint32_t threads = 0;
    std::uint64_t data_dir_bytes = 0;  // size of everything in the data folder
    std::uint64_t file_index_bytes = 0;  // held by the file list (or set aside while it builds)
};

// The self-check's limits. Starting values; real numbers go in docs/BUDGET.md once measured.
struct Limits {
    // Soft limit, below the Job Object's hard 150 MB cap, so the app can stop cleanly
    // before Windows starts refusing memory.
    std::uint64_t max_private_bytes = 135ull * 1024 * 1024;
    // The C: file list has its own allowance on top (a drive with ~2 million names needs
    // ~150 MB). Memory the list holds is not counted against max_private_bytes, up to this.
    std::uint64_t max_file_index_bytes = 200ull * 1024 * 1024;
    double max_cpu_percent = 5.0;            // sustained, see cpu_strikes_to_stop
    std::uint32_t max_handles = 2000;
    std::uint32_t max_threads = 32;
    // Database 200 MB + file index cache 100 MB + logs 25 MB, plus some room.
    std::uint64_t max_data_dir_bytes = 350ull * 1024 * 1024;
    // CPU spikes are normal; only stop if CPU is over its limit this many readings in a row.
    int cpu_strikes_to_stop = 5;
};

enum class Resource { memory, cpu, handles, threads, data_dir };

struct Violation {
    Resource resource;
    double value;
    double limit;
};

// One line for the log, e.g. "memory 140.2 MB over limit 135.0 MB".
std::string describe(const Violation& v);

// Every resource in `usage` that is over its limit. Pure function, no state.
std::vector<Violation> find_violations(const Usage& usage, const Limits& limits);

struct Verdict {
    bool stop = false;                  // true: shut down now
    std::vector<Violation> reasons;     // why we're stopping
    std::vector<Violation> warnings;    // over the limit, but not (yet) a reason to stop
};

// Decides, reading by reading, whether the app must stop.
// Memory, handles, threads and data folder: stop at the first reading over the limit.
// CPU: stop only after `cpu_strikes_to_stop` readings over the limit in a row.
class BudgetJudge {
public:
    explicit BudgetJudge(Limits limits = {}) : limits_(limits) {}

    Verdict judge(const Usage& usage);

    const Limits& limits() const { return limits_; }
    int cpu_strikes() const { return cpu_strikes_; }

private:
    Limits limits_;
    int cpu_strikes_ = 0;
};

}  // namespace pc
