#pragma once

#include "core/system_source.h"

#include <array>
#include <cstddef>

namespace pc {

// Existing IDs are stored in SQLite. Add metrics at the end, before count.
enum class Metric : std::size_t {
    cpu, memory_used, battery, receive, send, battery_design_wh, battery_full_charge_wh,
    battery_wear_percent, battery_rate_w, battery_plugged_fraction, battery_charging_fraction,
    battery_at_full_fraction, disk_used_percent, count
};

constexpr std::size_t metric_index(Metric metric) { return static_cast<std::size_t>(metric); }

struct MetricTotal {
    double sum = 0;
    std::int64_t count = 0;
};

struct MinuteBucket {
    std::int64_t start;  // UTC seconds since the Unix epoch
    std::array<MetricTotal, metric_index(Metric::count)> metrics{};
};

struct NetworkRate {
    std::string name;
    std::optional<double> receive_bytes_per_second;
    std::optional<double> send_bytes_per_second;
};

struct Reading {
    std::optional<double> cpu_percent;
    std::optional<MemoryReading> memory;
    std::optional<unsigned> battery_percent;
    std::vector<NetworkRate> adapters;
    std::optional<double> receive_bytes_per_second;
    std::optional<double> send_bytes_per_second;
    std::vector<GpuReading> gpus;
    std::optional<ProcessGpuUse> process_gpus;  // published with the process list, not here
};

struct PollResult {
    Reading current;
    std::optional<MinuteBucket> completed;
};

// Called by one sampling job at a time. Keeps only the last counters and the open minute.
class ReadingLoop {
public:
    explicit ReadingLoop(SystemSource& source) : source_(source) {}
    PollResult poll();
    PollResult poll(RawReadings raw);
    std::optional<MinuteBucket> flush();

private:
    SystemSource& source_;
    std::optional<RawReadings> previous_;
    std::optional<MinuteBucket> minute_;
};

}  // namespace pc
