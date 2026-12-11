#include "ipc/health_api.h"

#include "core/winget_list.h"
#include "ipc/hub.h"
#include "ipc/payloads.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace pc::ipc {
namespace {

using nlohmann::json;
using namespace std::chrono_literals;

constexpr std::int64_t day = 86400;
constexpr std::int64_t latest_time = 253402300799;  // last UTC second in year 9999
constexpr std::array schedules{
    std::pair{"system_events", 60s}, std::pair{"application_events", 60s},
    std::pair{"boot_events", 60s}, std::pair{"device_events", 60s}, std::pair{"usb_events", 60s},
    std::pair{"wer_crashes", 300s}, std::pair{"windows_update_history", 600s},
    std::pair{"pending_windows_updates", 21600s}, std::pair{"inventory", 86400s},
    std::pair{"disk_capacity", 60s},
};

std::int64_t integer(const json& value, std::int64_t min, std::int64_t max, const char* name) {
    if (!value.is_number_integer() ||
        (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(max))) {
        throw RequestError{"invalid_params", std::string(name) + " must be an integer in range"};
    }
    const auto number = value.get<std::int64_t>();
    if (number < min || number > max) {
        throw RequestError{"invalid_params", std::string(name) + " is out of range"};
    }
    return number;
}

std::int64_t number(const json& p, const char* key, std::int64_t fallback,
                    std::int64_t min = 0, std::int64_t max = latest_time) {
    const auto match = p.find(key);
    return match == p.end() ? fallback : integer(*match, min, max, key);
}

std::string text(const json& p, const char* key, std::size_t limit) {
    const auto match = p.find(key);
    if (match == p.end()) {
        return {};
    }
    if (!match->is_string() || match->get_ref<const std::string&>().size() > limit) {
        throw RequestError{"invalid_params", std::string(key) + " must be a string within its limit"};
    }
    return match->get<std::string>();
}

std::pair<std::int64_t, std::int64_t> range(const json& p, std::int64_t first, std::int64_t last,
                                            std::int64_t max_width) {
    const auto from = number(p, "from", first);
    const auto to = number(p, "to", last);
    if (to <= from || to - from > max_width) {
        throw RequestError{"invalid_params", "Expected a supported [from,to) UTC time range"};
    }
    return {from, to};
}

std::optional<HealthCursor> cursor(const json& p) {
    const auto it = p.find("before");
    if (it == p.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_object() || !it->contains("time") || !it->contains("id")) {
        throw RequestError{"invalid_params", "before requires a time and id"};
    }
    return HealthCursor{number(*it, "time", 0), number(*it, "id", 0, 1, std::numeric_limits<std::int64_t>::max())};
}

json event_json(const HealthRecord& record) {
    const auto& e = record.event;
    const auto explanation = e.code ? explain_health_event(e.provider, *e.code) : std::string_view{};
    return {{"id", record.id}, {"time", e.time}, {"source", record.source}, {"kind", e.kind},
            {"provider", e.provider}, {"code", e.code ? json(*e.code) : json(nullptr)},
            {"title", e.title}, {"detail", e.detail}, {"facts", e.facts},
            {"explanation", explanation.empty() ? json(nullptr) : json(explanation)}};
}

json page_json(const HealthPage& page) {
    auto events = json::array();
    for (const auto& record : page.records) {
        events.push_back(event_json(record));
    }
    json next = nullptr;
    if (page.next) {
        next = {{"time", page.next->time}, {"id", page.next->id}};
    }
    return {{"events", std::move(events)}, {"before", std::move(next)}};
}

json status_json(const HealthSourceState& state) {
    return {{"source", state.name}, {"state", state.state},
            {"attempted_at", state.attempted_at ? json(state.attempted_at) : json(nullptr)},
            {"observed_at", state.observed_at ? json(*state.observed_at) : json(nullptr)},
            {"history_gap_possible", state.data.is_object() && state.data.value("history_gap_possible", false)}};
}

std::string lower(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

json inventory_page(const json& data, const json& params, bool problems_only = false) {
    const auto offset = static_cast<std::size_t>(number(params, "offset", 0, 0, 4096));
    const auto limit = static_cast<std::size_t>(number(params, "limit", 50, 1, 100));
    const auto find = lower(text(params, "query", 160));
    auto rows = json::array();
    std::size_t matches = 0;
    if (data.is_array()) {
        for (const auto& item : data) {
            const auto problem = item.value("problem_code", json(nullptr));
            if ((problems_only && (!problem.is_number() || problem == 0)) ||
                (!find.empty() && lower(item.dump()).find(find) == std::string::npos)) {
                continue;
            }
            if (matches >= offset && rows.size() < limit) {
                rows.push_back(item);
            }
            ++matches;
        }
    }
    return {{"items", std::move(rows)}, {"total", matches},
            {"next_offset", offset + limit < matches ? json(offset + limit) : json(nullptr)}};
}

std::string_view metric_name(Metric metric) {
    switch (metric) {
    case Metric::cpu: return "cpu_percent";
    case Metric::memory_used: return "memory_used_bytes";
    case Metric::receive: return "receive_bytes_per_second";
    case Metric::send: return "send_bytes_per_second";
    case Metric::disk_used_percent: return "disk_used_percent";
    default: return {};
    }
}

void append_report_measurements(std::string& report, const json& values) {
    constexpr std::array measurements{
        std::pair{"disk_used_percent", "System drive used (%)"},
        std::pair{"estimated_network_bytes", "Estimated network bytes in sampled intervals"},
        std::pair{"peak_cpu_temperature_c", "Highest recorded CPU temperature (°C)"},
    };
    bool heading = false;
    for (const auto& [key, label] : measurements) {
        const auto item = values.find(key);
        if (item == values.end() || !item->is_number()) {
            continue;
        }
        if (!heading) {
            report += "\n## Measured values\n\n";
            heading = true;
        }
        std::ostringstream line;
        line << "- " << label << " — " << std::fixed << std::setprecision(1) << item->get<double>() << '\n';
        report += line.str();
    }
}

}  // namespace

HealthApi::HealthApi(ThreadPool& pool, StopSignal& stop, const std::unique_ptr<HistoryStore>& history,
                     std::mutex& history_mutex, const SpaceHistory* space, Collector collect, Clock now,
                     LiveSample live, Warn warn)
    : pool_(pool), stop_(stop), history_(history), history_mutex_(history_mutex), space_(space),
      collect_(std::move(collect)), now_(std::move(now)), live_(std::move(live)), warn_(std::move(warn)) {}

HealthApi::~HealthApi() {
    if (pending_) {
        pending_->wait();
    }
}

const std::array<std::string, 14>& HealthApi::methods() {
    static const std::array<std::string, 14> methods{
        "timeline", "timeline_moment", "save_slowdown_bookmark", "daily_summary", "health_report",
        "health_sources", "windows_update_history", "pending_windows_updates", "winget_updates",
        "winget_import", "device_inventory", "system_security", "system_diagnostics", "slowdown_check",
    };
    return methods;
}

bool HealthApi::handles(const std::string& method) const {
    return std::ranges::find(methods(), method) != methods().end();
}

HistoryStore& HealthApi::store() const {
    if (!history_) {
        throw RequestError{"unavailable", "The history database is unavailable"};
    }
    return *history_;
}

void HealthApi::request_probe(const std::string& source, const HealthSourceState& state,
                              std::int64_t interval) {
    if (state.attempted_at > 0 && now_() - state.attempted_at < interval) {
        return;
    }
    std::lock_guard lock(requested_mutex_);
    if (active_request_ != source && requested_.insert(source).second) {
        stop_.wake();
    }
}

bool HealthApi::security_active() const {
    return now_() < security_until_.load();
}

bool HealthApi::slowdown_active() const {
    return now_() < slowdown_until_.load();
}

void HealthApi::collect(std::string source) {
    try {
        HealthSourceState prior;
        {
            std::lock_guard lock(history_mutex_);
            prior = store().health_source(source);
        }
        const auto now = now_();
        auto batch = collect_(source, prior, now);
        if (stop_.requested() || batch.source != source) {
            return;
        }
        std::lock_guard lock(history_mutex_);
        auto& history = store();
        if (source == "disk_capacity" && batch.data && batch.data->contains("disk_used_percent")) {
            MinuteBucket bucket{(now / 60) * 60, {}};
            bucket.metrics[metric_index(Metric::disk_used_percent)] = {
                batch.data->at("disk_used_percent").get<double>(), 1};
            history.append(bucket);
        }
        history.import_health(batch);
    } catch (const RequestError&) {
        warn_("Batch 7 history unavailable");
    } catch (const std::exception&) {
        warn_("Batch 7 collection failed for " + source);
    }
}

void HealthApi::tick() {
    if (stop_.requested()) {
        return;
    }
    if (pending_) {
        if (pending_->wait_for(0s) != std::future_status::ready) {
            return;
        }
        pending_.reset();
        std::lock_guard lock(requested_mutex_);
        active_request_.clear();
    }
    {
        std::lock_guard lock(requested_mutex_);
        if (!requested_.empty()) {
            const auto source = *requested_.begin();
            pending_ = pool_.try_submit([this, source] { collect(source); });
            if (pending_) {
                active_request_ = source;
                requested_.erase(requested_.begin());
            }
            return;
        }
    }
    const auto tick_time = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < schedules.size(); ++i) {
        if (tick_time < next_[i]) {
            continue;
        }
        const auto [name, interval] = schedules[i];
        pending_ = pool_.try_submit([this, name] { collect(name); });
        if (pending_) {
            next_[i] = tick_time + interval;
        }
        return;
    }
}

json HealthApi::evidence(HistoryStore& history, std::int64_t at, std::int64_t radius) {
    const auto from = std::max<std::int64_t>(0, at - radius);
    const auto to = at + radius + 1;
    auto metrics = json::array();
    for (const auto& sample : history.metrics_in_range(from, to, 512)) {
        const auto key = metric_name(sample.metric);
        if (!key.empty() && sample.total.count > 0) {
            metrics.push_back({{"name", key}, {"start", sample.start}, {"seconds", static_cast<int>(sample.resolution)},
                               {"value", sample.total.sum / static_cast<double>(sample.total.count)}});
        }
    }
    auto sensors = json::array();
    const auto bucket = radius <= 300 ? 60 : 300;
    const auto sensor_points = history.sensor_history(from, to, bucket);
    for (const auto& sample : sensor_points) {
        if (sensors.size() == 512) {
            break;
        }
        if (sample.total.count > 0) {
            sensors.push_back({{"series", sample.series}, {"start", sample.start}, {"low", sample.total.min},
                               {"peak", sample.total.max}, {"mean", sample.total.sum /
                                static_cast<double>(sample.total.count)}});
        }
    }
    auto disk_changes = json::array();
    if (space_) {
        for (const auto& change : space_->events_in_range(from, to, 15)) {
            disk_changes.push_back({{"time", change.time}, {"path", change.path}, {"kind", change.kind},
                                    {"size_bytes", change.size}, {"delta_bytes", change.delta}});
        }
    }
    return {{"from", from}, {"to", to},
            {"timeline", page_json(history.health_events(from, to, "", std::nullopt, 30))},
            {"metrics", std::move(metrics)}, {"sensors", std::move(sensors)}, {"sensor_bucket_seconds", bucket},
            {"sensors_truncated", sensor_points.size() > 512},
            {"processes", process_history_to_json(history.process_minutes(from, to))},
            {"disk_changes", std::move(disk_changes)}, {"space_history_available", space_ != nullptr}};
}

json HealthApi::summary(HistoryStore& history, std::int64_t from, std::int64_t to) {
    auto measures = json{{"disk_used_percent", nullptr}, {"estimated_network_bytes", nullptr},
                         {"peak_cpu_temperature_c", nullptr}, {"network_samples", 0}};
    double network_bytes = 0.0;
    std::int64_t network_samples = 0;
    for (const auto& point : history.metrics_in_range(from, to, 32000)) {
        if (point.total.count <= 0) {
            continue;
        }
        if (point.metric == Metric::disk_used_percent && measures.at("disk_used_percent").is_null()) {
            measures["disk_used_percent"] = point.total.sum / static_cast<double>(point.total.count);
        }
        if ((point.metric == Metric::receive || point.metric == Metric::send) &&
            point.start >= from && point.start + static_cast<int>(point.resolution) <= to) {
            network_bytes += point.total.sum * 5.0;
            network_samples += point.total.count;
        }
    }
    if (network_samples > 0) {
        measures["estimated_network_bytes"] = network_bytes;
        measures["network_samples"] = network_samples;
    }
    std::optional<double> peak;
    for (const auto& sensor : history.sensor_history(from, to, day)) {
        const auto series = lower(sensor.series);
        if ((series.starts_with("cpu/") || series.find("cpu/") != series.npos) &&
            series.find("/temperature/") != series.npos) {
            peak = peak ? std::max(*peak, sensor.total.max) : sensor.total.max;
        }
    }
    if (peak) {
        measures["peak_cpu_temperature_c"] = *peak;
    }
    return {{"from", from}, {"to", to}, {"counts", history.health_counts(from, to)},
            {"measurements", std::move(measures)}};
}

json HealthApi::handle(const std::string& method, const json& params) {
    if (!params.is_object()) {
        throw RequestError{"invalid_params", "Expected a JSON object"};
    }
    const auto now = now_();
    std::lock_guard lock(history_mutex_);
    auto& history = store();
    if (method == "timeline" || method == "windows_update_history") {
        const auto [from, to] = range(params, std::max<std::int64_t>(0, now - health_retention_seconds),
                                       now + 1, health_retention_seconds + 1);
        const auto kind = method == "windows_update_history" ? "windows_update" : text(params, "kind", 40);
        if (!kind.empty() && health_kind_label(kind).empty()) {
            throw RequestError{"invalid_params", "Unknown timeline kind"};
        }
        const auto limit = static_cast<std::size_t>(number(params, "limit", 50, 1, health_page_limit));
        auto page = page_json(history.health_events(from, to, kind, cursor(params), limit));
        if (method == "windows_update_history") {
            page["status"] = status_json(history.health_source("windows_update_history"));
        }
        return page;
    }
    if (method == "timeline_moment") {
        const auto at = number(params, "at", -1);
        if (at < 0) {
            throw RequestError{"invalid_params", "at is required"};
        }
        return evidence(history, at, number(params, "radius_seconds", 300, 60, 900));
    }
    if (method == "save_slowdown_bookmark") {
        try {
            return event_json(history.save_health_bookmark(now, text(params, "note", 512),
                                                          text(params, "request_key", 96)));
        } catch (const std::length_error&) {
            throw RequestError{"full", "The slowdown bookmark limit has been reached"};
        }
    }
    if (method == "daily_summary" || method == "health_report") {
        const auto midnight = now / day * day;
        const auto from_default = method == "daily_summary" ? std::max<std::int64_t>(0, midnight - day)
                                                             : std::max<std::int64_t>(0, now - day);
        const auto [from, to] = range(params, from_default, method == "daily_summary" ? midnight : now + 1, 26 * 3600);
        auto result = summary(history, from, to);
        if (method == "daily_summary") {
            return result;
        }
        const auto option = params.find("include_private");
        if (option != params.end() && !option->is_boolean()) {
            throw RequestError{"invalid_params", "include_private must be a boolean"};
        }
        const bool include_private = option != params.end() && option->get<bool>();
        const auto page = history.health_events(from, to, "", std::nullopt, 20);
        auto report = health_report(result.at("counts"), page.records, include_private);
        append_report_measurements(report, result.at("measurements"));
        return {{"markdown", std::move(report)}, {"include_private", include_private},
                {"from", from}, {"to", to}};
    }
    if (method == "health_sources") {
        auto result = json::array();
        for (const auto& [source, interval] : schedules) {
            static_cast<void>(interval);
            auto status = status_json(history.health_source(source));
            result.push_back(std::move(status));
        }
        for (const auto source : {"winget", "security", "diagnostics", "slowdown"}) {
            result.push_back(status_json(history.health_source(source)));
        }
        return result;
    }
    if (method == "winget_import") {
        const auto status = static_cast<std::uint32_t>(number(params, "exit_code", 0,
            std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::uint32_t>::max()));
        const auto batch = read_winget_list(text(params, "output", health_snapshot_bytes), status, now);
        history.import_health(batch);
        return status_json(history.health_source("winget"));
    }
    if (method == "pending_windows_updates" || method == "winget_updates" || method == "device_inventory") {
        const auto source = method == "winget_updates" ? "winget" :
                            method == "device_inventory" ? "inventory" : "pending_windows_updates";
        const auto saved = history.health_source(source);
        const auto& rows = method == "device_inventory" && saved.data.is_object() && saved.data.contains("devices")
                               ? saved.data.at("devices") : saved.data;
        auto result = inventory_page(rows, params);
        result["status"] = status_json(saved);
        if (method == "pending_windows_updates") {
            result["offline"] = true;
        }
        return result;
    }
    if (method == "system_security") {
        security_until_.store(now + 60);
        const auto state = history.health_source("security");
        request_probe("security", state, 60);
        const auto live = live_();
        return {{"status", status_json(state)}, {"checks", state.data},
                {"unsigned_processes", live.value("unsigned_processes", json::array())},
                {"checked_signatures", live.value("checked_signatures", 0)}};
    }
    if (method == "system_diagnostics") {
        const auto state = history.health_source("diagnostics");
        request_probe("diagnostics", state, 60);
        const auto inventory = history.health_source("inventory");
        const auto devices = inventory.data.is_object() ? inventory.data.value("devices", json::array()) : json::array();
        const auto from = std::max<std::int64_t>(0, now - health_retention_seconds);
        auto events = json::object();
        for (const char* kind : {"memory_test", "disk_check", "usb", "boot_performance", "blue_screen", "clock_sync"}) {
            events[kind] = page_json(history.health_events(from, now + 1, kind, std::nullopt, 15));
        }
        const auto live = live_();
        const auto wer = history.health_source("wer_crashes");
        return {{"status", status_json(state)}, {"results", state.data}, {"recorded_events", std::move(events)},
                {"crash_reports", inventory_page(wer.data, params)}, {"crash_reports_status", status_json(wer)},
                {"devices", inventory_page(devices, params, true)}, {"device_status", status_json(inventory)},
                {"uptime_seconds", live.value("uptime_seconds", json(nullptr))}};
    }
    if (method == "slowdown_check") {
        slowdown_until_.store(now + 20);
        const auto state = history.health_source("slowdown");
        request_probe("slowdown", state, 10);
        const auto live = live_();
        auto observations = json::array();
        for (const auto& [key, label] : {std::pair{"cpu_percent", "CPU load is high"},
                                        std::pair{"memory_used_percent", "Memory use is high"}}) {
            const auto value = live.value(key, json(nullptr));
            if (value.is_number() && value.get<double>() >= 90) {
                observations.push_back({{"signal", key}, {"value", value}, {"text", label}});
            }
        }
        if (state.data.is_object() && now - state.attempted_at <= 30) {
            const auto busy = state.data.value("disk_busy_percent", json(nullptr));
            if (busy.is_number() && busy.get<double>() >= 90) {
                observations.push_back({{"signal", "disk_busy_percent"}, {"value", busy},
                                        {"text", "The system drive was busy during the sample"}});
            }
        }
        return {{"status", status_json(state)}, {"sample", live}, {"disk", state.data},
                {"observations", std::move(observations)}};
    }
    throw RequestError{"unknown_method", "Unknown Batch 7 method"};
}

}  // namespace pc::ipc
