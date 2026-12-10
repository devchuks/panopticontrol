#pragma once

#include "core/reading_loop.h"
#include "core/process_monitor.h"

#include <cstdint>
#include <filesystem>
#include <memory>

namespace pc {

enum class HistoryResolution : int { minute = 60, hour = 3600, day = 86400 };

struct HistoryLimits {
    std::uint64_t database_bytes = 190'000'000;
    std::uint64_t journal_bytes = 10'000'000;

    std::uint64_t total_bytes() const { return database_bytes + journal_bytes; }
};

std::uintmax_t history_file_bytes(const std::filesystem::path& database);

class HistoryStore {
public:
    explicit HistoryStore(const std::filesystem::path& database, HistoryLimits limits = {});
    ~HistoryStore();

    // Serialize calls. An open connection belongs to the service's single writer.
    void append(const MinuteBucket& bucket);
    void append_processes(const ProcessMinute& minute);
    void maintain(std::int64_t now);
    std::optional<MetricTotal> read(HistoryResolution resolution, std::int64_t start, Metric metric);
    std::vector<ProcessMinute> recent_process_minutes();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pc
