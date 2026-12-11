#pragma once

#include "core/hardware.h"
#include "core/network.h"
#include "core/health.h"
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

struct MetricHistoryPoint {
    std::int64_t start;
    MetricTotal total;
};

struct TimedMetric {
    std::int64_t start;
    HistoryResolution resolution;
    Metric metric;
    MetricTotal total;
};

struct SensorHistoryPoint {
    std::string series;
    std::int64_t start;  // bucket start, a multiple of the bucket width
    SensorTotal total;
};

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
    std::vector<ProcessMinute> process_minutes(std::int64_t from, std::int64_t to);
    std::vector<TimedMetric> metrics_in_range(std::int64_t from, std::int64_t to, unsigned limit);

    void import_health(const HealthBatch& batch);
    HealthSourceState health_source(const std::string& name);
    HealthPage health_events(std::int64_t from, std::int64_t to, const std::string& kind,
                             std::optional<HealthCursor> before, std::size_t limit);
    nlohmann::json health_counts(std::int64_t from, std::int64_t to);
    HealthRecord save_health_bookmark(std::int64_t now, const std::string& note,
                                      const std::string& request_key);
    std::vector<MetricHistoryPoint> recent_metric(HistoryResolution resolution, Metric metric,
                                                  unsigned limit);

    // Temperatures and throttling: minute rows roll up with the other history (hourly after
    // 7 days, daily after 90). A read merges stored rows into buckets of `bucket_seconds`
    // that overlap [from, to), keeping the lowest, highest and average of each series.
    void append_sensors(const SensorMinute& minute);
    std::vector<SensorHistoryPoint> sensor_history(std::int64_t from, std::int64_t to,
                                                   std::int64_t bucket_seconds);

    void append_network(std::span<const NetworkUsageRow> usage, int oldest_day);
    std::vector<NetworkUsageRow> network_usage(int first_day, int last_day);
    std::optional<std::string> network_setting(const std::string& key);
    void set_network_setting(const std::string& key, const std::string& value);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pc
