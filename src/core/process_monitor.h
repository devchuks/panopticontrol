#pragma once

#include "core/process_source.h"

#include <map>

namespace pc {

inline constexpr std::size_t max_processes = 4096;
inline constexpr std::size_t leaders_per_metric = 10;

struct ProcessUsage {
    ProcessId id;
    std::string name;
    std::optional<double> cpu_percent;
    std::optional<std::uint64_t> ram_bytes;
};

struct ProcessRow : ProcessUsage {
    std::uint32_t parent = 0;
    std::size_t depth = 0;
    ProcessSignature signature;
    std::string path;  // from the snapshot, so it's there before the signature check (icons)
};

struct ProcessMinute {
    std::int64_t start;
    std::vector<ProcessUsage> leaders;
};

struct ProcessPoll {
    std::vector<ProcessRow> tree;
    std::optional<ProcessMinute> completed;
};

class ProcessMonitor {
public:
    explicit ProcessMonitor(ProcessSource& source) : source_(source) {}
    ProcessPoll poll();
    std::optional<ProcessMinute> flush();

    // The caller schedules one check at a time and offers its result back on the sampling thread.
    std::optional<ProcessId> next_signature() const;
    void accept_signature(ProcessId id, ProcessSignature result);

private:
    struct Tracked {
        ProcessId id;
        std::optional<std::uint64_t> cpu_time;
        ProcessSignature signature;
    };

    ProcessSource& source_;
    std::map<std::uint32_t, Tracked> previous_;
    std::optional<std::chrono::steady_clock::time_point> captured_;
    std::optional<std::int64_t> minute_;
    std::map<ProcessId, ProcessUsage> peaks_;
};

}  // namespace pc
