#include "ipc/hardware_payload.h"

#include "ipc/hub.h"

#include <algorithm>

namespace pc::ipc {
namespace {

using nlohmann::json;

template<class T>
json nullable(const std::optional<T>& value) {
    return value ? json(*value) : json(nullptr);
}

json counter(const std::optional<std::uint64_t>& value) {
    // Preserve 64-bit counters in clients that parse JSON numbers as doubles.
    return value ? json(std::to_string(*value)) : json(nullptr);
}

}  // namespace

void NvidiaLimitDisplay::Flag::observe(bool raw) {
    if (raw == active) {
        pending = false;
    } else if (pending) {
        active = raw;
        pending = false;
    } else {
        pending = true;
    }
}

void NvidiaLimitDisplay::reset() {
    last_sample_.reset();
    adapters_ = {};
}

void NvidiaLimitDisplay::apply(nlohmann::json& sensors) {
    const auto timestamp = sensors.find("sampled_at");
    const auto events = sensors.find("nvidia_clock_events");
    if (timestamp == sensors.end() || !timestamp->is_number_integer() ||
        events == sensors.end() || !events->is_array()) {
        reset();
        return;
    }
    const auto at = timestamp->get<std::int64_t>();
    if (at <= 0) {
        reset();
        return;
    }
    if (last_sample_ && (at < *last_sample_ || at - *last_sample_ > 15)) reset();
    const bool fresh = !last_sample_ || at > *last_sample_;
    last_sample_ = at;

    std::array<bool, 32> seen{};
    for (auto& event : *events) {
        const auto device_index = event.find("device_index");
        if (device_index == event.end() || !device_index->is_number_integer()) continue;
        const auto number = device_index->get<std::int64_t>();
        if (number < 0 || number >= static_cast<std::int64_t>(adapters_.size())) continue;
        const auto index = static_cast<std::size_t>(number);
        if (seen[index]) continue;
        seen[index] = true;
        const auto name = event.find("device_name");
        const std::string id = name != event.end() && name->is_string() ? name->get<std::string>() : "";
        auto& adapter = adapters_[index];
        if (!adapter || adapter->name != id) adapter = Adapter{id, {}, {}};

        const auto filter = [&](const char* field, const char* raw_field, Flag& flag) {
            const auto value = event.find(field);
            if (value == event.end() || !value->is_boolean()) {
                if (fresh) flag = {};
                return;
            }
            const bool raw = value->get<bool>();
            if (fresh) flag.observe(raw);
            *value = flag.active;
            event[raw_field] = raw;
        };
        filter("thermal_throttling", "raw_thermal_throttling", adapter->thermal);
        filter("power_capped", "raw_power_capped", adapter->power);
    }
    if (fresh) {
        for (std::size_t i = 0; i < adapters_.size(); ++i) {
            if (!seen[i]) adapters_[i].reset();
        }
    }
}

nlohmann::json hardware_to_json(const HardwareSnapshot& snapshot,
                               const std::optional<nlohmann::json>& sensors) {
    json drives = nullptr;
    if (snapshot.nvme_drives) {
        drives = json::array();
        for (const auto& drive : *snapshot.nvme_drives) {
            json health = nullptr;
            if (drive.health) {
                const auto& info = *drive.health;
                health = {{"temperature_c", nullable(info.temperature_c)},
                          {"available_spare_percent", nullable(info.available_spare_percent)},
                          {"percentage_used", info.percentage_used},
                          {"critical_warning", info.critical_warning},
                          {"host_written_bytes", counter(info.host_written_bytes)},
                          {"unsafe_shutdowns", counter(info.unsafe_shutdowns)}};
            }
            drives.push_back({{"disk_number", drive.disk_number},
                              {"model", drive.model.empty() ? json(nullptr) : json(drive.model)},
                              {"health", std::move(health)}});
        }
    }
    const auto& battery = snapshot.battery;
    return {
        {"sampled_at", nullable(snapshot.sampled_at)},
        {"battery", {{"present", nullable(battery.present)},
                     {"plugged_in", nullable(battery.plugged_in)},
                     {"charging", nullable(battery.charging)},
                     {"charge_percent", nullable(battery.charge_percent)},
                     {"remaining_seconds", nullable(battery.remaining_seconds)},
                     {"design_wh", nullable(battery.design_wh)},
                     {"full_charge_wh", nullable(battery.full_charge_wh)},
                     {"remaining_wh", nullable(battery.remaining_wh)},
                     {"rate_w", nullable(battery.rate_w)},
                     {"wear_percent", nullable(battery.wear_percent)}}},
        {"nvme_sampled_at", nullable(snapshot.drives_sampled_at)},
        {"nvme_drives", std::move(drives)},
        {"windows_power_plan", snapshot.windows_power_plan
            ? json{{"id", snapshot.windows_power_plan->id}, {"name", nullable(snapshot.windows_power_plan->name)}}
            : json(nullptr)},
        {"lenovo", {{"vantage_charge_mode", nullable(snapshot.lenovo_charge_mode)},
                    {"charge_limit_percent", nullptr},
                    {"power_mode", sensors ? sensors->at("lenovo_power_mode") : json(nullptr)}}},
        {"sensors", nullable(sensors)},
    };
}

nlohmann::json battery_history_to_json(HistoryStore& store, const nlohmann::json& params) {
    constexpr std::pair<const char*, Metric> metrics[]{
        {"charge_percent", Metric::battery}, {"design_wh", Metric::battery_design_wh},
        {"full_charge_wh", Metric::battery_full_charge_wh}, {"wear_percent", Metric::battery_wear_percent},
        {"rate_w", Metric::battery_rate_w}, {"plugged_fraction", Metric::battery_plugged_fraction},
        {"charging_fraction", Metric::battery_charging_fraction}, {"at_full_fraction", Metric::battery_at_full_fraction},
    };
    const auto resolution_value = params.find("resolution_seconds");
    if (resolution_value != params.end() && (!resolution_value->is_number_integer() ||
        (*resolution_value != 60 && *resolution_value != 3600 && *resolution_value != 86400))) {
        throw RequestError{"bad_params", "resolution_seconds must be 60, 3600 or 86400"};
    }
    const auto limit_value = params.find("limit");
    unsigned limit = 96;
    if (limit_value != params.end()) {
        if (!limit_value->is_number_integer() || *limit_value < 1 || *limit_value > 720) {
            throw RequestError{"bad_params", "limit must be an integer between 1 and 720"};
        }
        limit = limit_value->get<unsigned>();
    }
    const auto resolution = resolution_value == params.end() ? HistoryResolution::minute
        : static_cast<HistoryResolution>(resolution_value->get<int>());
    json points = json::array();
    for (const auto& [name, metric] : metrics) {
        const auto rows = store.recent_metric(resolution, metric, limit);
        for (const auto& row : rows) {
            points.push_back({{"start", row.start}, {"metric", name},
                              {"average", row.total.sum / static_cast<double>(row.total.count)},
                              {"samples", row.total.count}});
        }
    }
    return {{"resolution_seconds", static_cast<int>(resolution)}, {"points", std::move(points)}};
}

std::vector<SensorSample> sensor_samples(const nlohmann::json& sensors) {
    std::vector<SensorSample> samples;
    const auto readings = sensors.find("readings");
    if (readings != sensors.end() && readings->is_array()) {
        for (const auto& reading : *readings) {
            // 0 °C or below means "not read" (see the helper), never a real reading.
            if (reading.value("unit", "") == "celsius" && reading.contains("id") &&
                reading["id"].is_string() && reading.contains("value") && reading["value"].is_number() &&
                reading["value"].get<double>() > 0) {
                samples.push_back({reading["id"].get<std::string>(), reading["value"].get<double>()});
            }
        }
    }
    const auto clocks = sensors.find("nvidia_clock_events");
    if (clocks != sensors.end() && clocks->is_array()) {
        for (const auto& device : *clocks) {
            const auto index = device.find("device_index");
            if (index == device.end() || !index->is_number_integer()) {
                continue;
            }
            const auto prefix = "/nvidia/" + std::to_string(index->get<long long>()) + "/throttle/";
            for (const auto& [field, kind] : {std::pair{"thermal_throttling", "thermal"},
                                              std::pair{"power_capped", "power"}}) {
                const auto flag = device.find(field);
                if (flag != device.end() && flag->is_boolean()) {
                    samples.push_back({prefix + kind, flag->get<bool>() ? 1.0 : 0.0});
                }
            }
        }
    }
    return samples;
}

std::vector<SensorSample> nvme_samples(const std::vector<NvmeDrive>& drives) {
    std::vector<SensorSample> samples;
    for (const auto& drive : drives) {
        if (drive.health && drive.health->temperature_c) {
            samples.push_back({"/nvme/" + std::to_string(drive.disk_number) + "/temperature",
                               *drive.health->temperature_c});
        }
    }
    return samples;
}

nlohmann::json sensor_history_to_json(HistoryStore& store, const nlohmann::json& params,
                                      std::int64_t now) {
    constexpr std::int64_t minute = 60, hour = 3600, day = 86400;
    const auto integer = [&params](const char* name, std::int64_t fallback, std::int64_t low,
                                   std::int64_t high) {
        const auto value = params.find(name);
        if (value == params.end()) {
            return fallback;
        }
        if (!value->is_number_integer() || *value < low || *value > high) {
            throw RequestError{"bad_params", std::string(name) + " must be an integer from " +
                                                 std::to_string(low) + " to " + std::to_string(high)};
        }
        return value->get<std::int64_t>();
    };
    const auto range = integer("range_seconds", hour, minute, 30 * day);
    const auto max_points = integer("max_points", 360, 10, 720);

    std::optional<std::vector<std::string>> wanted;
    if (const auto series = params.find("series"); series != params.end()) {
        if (!series->is_array() || series->size() > 64 ||
            !std::all_of(series->begin(), series->end(), [](const json& id) { return id.is_string(); })) {
            throw RequestError{"bad_params", "series must be a list of at most 64 IDs"};
        }
        wanted = series->get<std::vector<std::string>>();
    }

    // Wide enough for max_points buckets, in whole minutes (whole hours once rows are hourly).
    const auto unit = range > 7 * day ? hour : minute;
    auto bucket = (range + max_points - 1) / max_points;
    bucket = std::max(unit, (bucket + unit - 1) / unit * unit);

    json series = json::array();
    for (auto& point : store.sensor_history(now - range, now + 1, bucket)) {
        if (wanted && std::find(wanted->begin(), wanted->end(), point.series) == wanted->end()) {
            continue;
        }
        if (series.empty() || series.back()["id"] != point.series) {
            const bool throttle = point.series.find("/throttle/") != std::string::npos;
            series.push_back({{"id", point.series}, {"kind", throttle ? "throttle" : "temperature"},
                              {"points", json::array()}});
        }
        const auto& total = point.total;
        series.back()["points"].push_back(
            {{"start", point.start}, {"min", total.min},
             {"average", total.sum / static_cast<double>(total.count)}, {"max", total.max},
             {"samples", total.count}});
    }
    return {{"range_seconds", range}, {"bucket_seconds", bucket}, {"from", now - range},
            {"to", now}, {"series", std::move(series)}};
}

}  // namespace pc::ipc
