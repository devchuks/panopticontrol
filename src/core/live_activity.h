#pragma once

#include "core/process_monitor.h"
#include "core/system_source.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>

namespace pc {

inline constexpr std::uint32_t live_process_limit = max_processes;
inline constexpr std::size_t live_row_limit = 128;

enum class ActivityKind { sent, received, read, written };

struct LiveCounts {
    std::uint64_t sent = 0, received = 0, read = 0, written = 0;
};

struct LiveRow {
    ProcessId id;
    std::string name;
    LiveCounts counts;
    std::optional<std::vector<double>> gpu;
};

struct LiveWriter {
    ProcessId id;
    std::string name;
    std::uint64_t writes;
};

struct LiveSample {
    std::vector<LiveRow> rows;
    std::vector<std::string> gpus;
    std::vector<LiveWriter> writers;
    bool partial = false;
    bool watch_partial = false;
};

// Owns the in-memory counters for one trace. Inputs use the same 100 ns clock as ProcessId.started.
// Its caller serializes access between event ingestion and snapshot publication.
class LiveActivity {
public:
    void add(std::uint32_t pid, std::uint64_t at, ActivityKind kind, std::uint64_t bytes);
    void lost();
    void unattributed() { partial_ = true; }
    LiveSample take(std::span<const ProcessRow> processes, const ProcessGpuUse* gpu = nullptr);

    void begin_watch();
    void end_watch();
    void file_name(std::uint64_t key, bool matches);
    bool watches_file(std::uint64_t key) const { return watched_keys_.contains(key); }
    void file_write(std::uint64_t key, std::uint64_t request, std::uint32_t pid, std::uint64_t at);
    void file_complete(std::uint64_t request, std::uint64_t at, bool success);
    void expire_writes(std::uint64_t now);

private:
    struct Bucket {
        LiveCounts counts;
        std::uint64_t first = 0;
    };

    struct PendingWrite {
        std::uint32_t pid;
        std::uint64_t at;
    };

    std::map<std::uint32_t, Bucket> buckets_;
    std::map<std::uint32_t, std::uint64_t> gpu_baseline_;
    bool partial_ = false;
    bool watching_ = false;
    bool watch_partial_ = false;
    std::set<std::uint64_t> watched_keys_;
    std::map<std::uint64_t, PendingWrite> pending_writes_;
    std::vector<PendingWrite> completed_writes_;
    std::map<ProcessId, LiveWriter> writers_;
};

}  // namespace pc
