#pragma once

#include "core/reading_loop.h"

#include <map>
#include <span>
#include <string>

namespace pc {

struct BatteryReading {
    std::optional<bool> present;
    std::optional<bool> plugged_in;
    std::optional<bool> charging;
    std::optional<unsigned> charge_percent;
    std::optional<unsigned> remaining_seconds;
    std::optional<double> design_wh;
    std::optional<double> full_charge_wh;
    std::optional<double> remaining_wh;
    std::optional<double> rate_w;  // Positive = charging, negative = draining.
    std::optional<double> wear_percent;
};

struct BatteryPack {
    bool relative = false;
    std::uint32_t design_capacity = 0;
    std::uint32_t full_charge_capacity = 0;
    std::uint32_t current_capacity = UINT32_MAX;
    std::int32_t rate = INT32_MIN;
};

// Only physical system batteries are passed in. Relative units cannot be added across packs.
void add_battery_pack_readings(BatteryReading& reading, std::span<const BatteryPack> packs);

struct NvmeHealth {
    std::optional<double> temperature_c;
    std::optional<unsigned> available_spare_percent;
    unsigned percentage_used;
    unsigned critical_warning;
    std::optional<std::uint64_t> host_written_bytes;
    std::optional<std::uint64_t> unsafe_shutdowns;
};

std::optional<NvmeHealth> decode_nvme_health(std::span<const std::uint8_t> log_page);

struct NvmeDrive {
    unsigned disk_number;
    std::string model;
    std::optional<NvmeHealth> health;
};

struct WindowsPowerPlan {
    std::string id;
    std::optional<std::string> name;
};

struct HardwareSnapshot {
    std::optional<std::int64_t> sampled_at;
    BatteryReading battery;
    std::optional<std::int64_t> drives_sampled_at;
    std::optional<std::vector<NvmeDrive>> nvme_drives;
    std::optional<std::string> lenovo_charge_mode;
    std::optional<WindowsPowerPlan> windows_power_plan;
};

class BatteryHistorySampler {
public:
    std::optional<MinuteBucket> add(std::int64_t sampled_at, const BatteryReading& reading);
    std::optional<MinuteBucket> flush();

private:
    std::optional<MinuteBucket> minute_;
};

// One sensor series over a bucket: the average, and the lowest and highest sample, so a short
// spike stays visible after averaging. Throttling series hold 0 or 1 per sample.
struct SensorTotal {
    double sum = 0;
    std::int64_t count = 0;
    double min = 0;
    double max = 0;
};

struct SensorMinute {
    std::int64_t start;  // UTC seconds, a whole minute
    std::map<std::string, SensorTotal> series;
};

struct SensorSample {
    std::string series;
    double value;
};

class SensorHistorySampler {
public:
    // A minute keeps at most this many series; later new ones wait for the next minute.
    static constexpr std::size_t max_series = 32;

    // Returns the previous minute once a sample from a later minute arrives.
    std::optional<SensorMinute> add(std::int64_t sampled_at, std::span<const SensorSample> samples);
    std::optional<SensorMinute> flush();

private:
    std::optional<SensorMinute> minute_;
};

}  // namespace pc
