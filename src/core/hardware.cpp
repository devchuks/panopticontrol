#include "core/hardware.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pc {
namespace {

std::optional<std::uint64_t> little_endian_counter(std::span<const std::uint8_t> bytes,
                                                  std::uint64_t multiplier = 1) {
    std::uint64_t value = 0;
    for (auto at = bytes.rbegin(); at != bytes.rend(); ++at) {
        const auto byte = *at;
        if (value > (UINT64_MAX - byte) / 256) {
            return std::nullopt;
        }
        value = value * 256 + byte;
    }
    if (value > UINT64_MAX / multiplier) {
        return std::nullopt;
    }
    return value * multiplier;
}

void accumulate(MinuteBucket& minute, Metric metric, std::optional<double> value) {
    if (value) {
        auto& total = minute.metrics[metric_index(metric)];
        total.sum += *value;
        ++total.count;
    }
}

}  // namespace

void add_battery_pack_readings(BatteryReading& reading, std::span<const BatteryPack> packs) {
    if (packs.empty()) {
        return;
    }
    reading.present = true;
    const bool absolute = std::none_of(packs.begin(), packs.end(), [](const auto& pack) {
        return pack.relative;
    });
    if (!absolute && packs.size() > 1) {
        return;
    }
    std::uint64_t design = 0, full = 0, remaining = 0;
    std::int64_t rate = 0;
    bool have_design = true, have_full = true, have_remaining = true, have_rate = true;
    for (const auto& pack : packs) {
        have_design &= pack.design_capacity != 0 && pack.design_capacity != UINT32_MAX;
        have_full &= pack.full_charge_capacity != 0 && pack.full_charge_capacity != UINT32_MAX;
        have_remaining &= pack.current_capacity != UINT32_MAX;
        have_rate &= pack.rate != INT32_MIN;
        design += pack.design_capacity;
        full += pack.full_charge_capacity;
        remaining += pack.current_capacity;
        rate += pack.rate;
    }
    if (have_design && have_full) {
        reading.wear_percent = std::max(0.0, 100.0 * (1.0 - static_cast<double>(full) /
                                                               static_cast<double>(design)));
    }
    if (absolute) {
        if (have_design) reading.design_wh = static_cast<double>(design) / 1000.0;
        if (have_full) reading.full_charge_wh = static_cast<double>(full) / 1000.0;
        if (have_remaining) reading.remaining_wh = static_cast<double>(remaining) / 1000.0;
        if (have_rate) reading.rate_w = static_cast<double>(rate) / 1000.0;
    }
}

std::optional<NvmeHealth> decode_nvme_health(std::span<const std::uint8_t> log_page) {
    if (log_page.size() < 512) {
        return std::nullopt;
    }
    // A working drive always reports a composite temperature in kelvin. Zero means Windows
    // handed back an empty page (seen live on one drive), so every other field is meaningless too.
    const unsigned kelvin = log_page[1] + 256u * log_page[2];
    if (kelvin == 0) {
        return std::nullopt;
    }
    NvmeHealth health{};
    health.temperature_c = static_cast<double>(kelvin) - 273.15;
    if (log_page[3] <= 100) {
        health.available_spare_percent = log_page[3];
    }
    health.percentage_used = log_page[5];
    health.critical_warning = log_page[0];
    health.host_written_bytes = little_endian_counter(log_page.subspan(48, 16), 512'000);
    health.unsafe_shutdowns = little_endian_counter(log_page.subspan(144, 16));
    return health;
}

std::optional<MinuteBucket> BatteryHistorySampler::add(std::int64_t sampled_at,
                                                       const BatteryReading& reading) {
    const auto start = std::chrono::floor<std::chrono::minutes>(std::chrono::seconds(sampled_at));
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(start).count();
    std::optional<MinuteBucket> completed;
    if (!minute_ || minute_->start != seconds) {
        completed = std::exchange(minute_, MinuteBucket{seconds});
    }
    accumulate(*minute_, Metric::battery_design_wh, reading.design_wh);
    accumulate(*minute_, Metric::battery_full_charge_wh, reading.full_charge_wh);
    accumulate(*minute_, Metric::battery_wear_percent, reading.wear_percent);
    accumulate(*minute_, Metric::battery_rate_w, reading.rate_w);
    accumulate(*minute_, Metric::battery_plugged_fraction, reading.plugged_in);
    accumulate(*minute_, Metric::battery_charging_fraction, reading.charging);
    if (reading.charge_percent) {
        accumulate(*minute_, Metric::battery_at_full_fraction, *reading.charge_percent == 100);
    }
    return completed;
}

std::optional<MinuteBucket> BatteryHistorySampler::flush() {
    return std::exchange(minute_, std::nullopt);
}

std::optional<SensorMinute> SensorHistorySampler::add(std::int64_t sampled_at,
                                                      std::span<const SensorSample> samples) {
    const auto start = std::chrono::floor<std::chrono::minutes>(std::chrono::seconds(sampled_at));
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(start).count();
    std::optional<SensorMinute> completed;
    if (!minute_ || minute_->start != seconds) {
        completed = std::exchange(minute_, SensorMinute{seconds, {}});
        if (completed && completed->series.empty()) {
            completed.reset();
        }
    }
    for (const auto& sample : samples) {
        if (!std::isfinite(sample.value)) {
            continue;
        }
        auto found = minute_->series.find(sample.series);
        if (found == minute_->series.end()) {
            if (minute_->series.size() >= max_series) {
                continue;
            }
            found = minute_->series.emplace(sample.series, SensorTotal{0, 0, sample.value, sample.value}).first;
        }
        auto& total = found->second;
        total.sum += sample.value;
        ++total.count;
        total.min = std::min(total.min, sample.value);
        total.max = std::max(total.max, sample.value);
    }
    return completed;
}

std::optional<SensorMinute> SensorHistorySampler::flush() {
    auto minute = std::exchange(minute_, std::nullopt);
    if (minute && minute->series.empty()) {
        minute.reset();
    }
    return minute;
}

}  // namespace pc
