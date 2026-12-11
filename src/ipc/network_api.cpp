#include "ipc/network_api.h"

#include "ipc/hub.h"

#include <algorithm>
#include <set>

namespace pc::ipc {
namespace {

using nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::int64_t day_seconds = 86400;

std::int64_t wall_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string encode(const json& value) {
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string fingerprint(std::string_view value) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char ch : value) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    return std::to_string(hash);
}

json saved_json(HistoryStore& store, const std::string& key) {
    const auto value = store.network_setting(key);
    return value ? json::parse(*value, nullptr, false) : json(nullptr);
}

std::int64_t cap_integer(const json& value, std::int64_t max) {
    if (!value.is_number_integer() ||
        (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(max)))
        throw RequestError{"invalid_argument", "Expected an integer in range"};
    const auto number = value.get<std::int64_t>();
    if (number < 1 || number > max) throw RequestError{"invalid_argument", "Expected an integer in range"};
    return number;
}

std::string string_argument(const json& value, std::size_t limit) {
    if (!value.is_string()) throw RequestError{"invalid_argument", "Expected text"};
    const auto& text = value.get_ref<const std::string&>();
    if (text.empty() || text.size() > limit || text.find('\0') != std::string::npos)
        throw RequestError{"invalid_argument", "Invalid length or character"};
    return text;
}

json normalize_settings(const json& changes, json current) {
    for (auto field = changes.begin(); field != changes.end(); ++field) {
        if (field.key() == "cap_bytes") {
            current["cap_bytes"] = field->is_null() ? json(nullptr) : json(cap_integer(*field, 1'000'000'000'000'000ll));
        } else if (field.key() == "cap_adapters") {
            if (!field->is_array() || field->size() > 64)
                throw RequestError{"invalid_argument", "Choose at most 64 adapters"};
            std::set<std::string> ids;
            for (const auto& item : *field) ids.insert(string_argument(item, 64));
            current["cap_adapters"] = ids;
        } else if (field.key() == "allow_speed_test" && field->is_boolean()) {
            current["allow_speed_test"] = *field;
        } else {
            throw RequestError{"invalid_argument", "Unknown or invalid network setting"};
        }
    }
    return current;
}

json rate_history(HistoryStore& store, const json& params) {
    const auto range = params.value("range", std::string("1h"));
    unsigned limit = 60;
    if (range == "10m") limit = 10;
    else if (range == "24h") limit = 1440;
    else if (range == "7d") limit = 7 * 24 * 60;
    else if (range != "1h") throw RequestError{"invalid_argument", "Expected 10m, 1h, 24h or 7d"};
    const auto stride = range == "7d" ? 1800 : range == "24h" ? 300 : 60;
    const auto end = wall_seconds() / 60 * 60;
    const auto start = end - 60 * static_cast<std::int64_t>(limit);
    std::map<std::int64_t, std::array<MetricTotal, 2>> buckets;
    for (const auto metric : {Metric::receive, Metric::send}) {
        for (const auto& point : store.recent_metric(HistoryResolution::minute, metric, limit)) {
            if (point.start < start || point.start >= end) continue;
            auto& value = buckets[point.start / stride * stride][metric == Metric::receive ? 0 : 1];
            value.sum += point.total.sum;
            value.count += point.total.count;
        }
    }
    json points = json::array();
    for (const auto& [at, values] : buckets) {
        json point = {{"at", at}};
        const auto& [rx, tx] = values;
        point["received_bytes_per_second"] = rx.count ? json(rx.sum / static_cast<double>(rx.count)) : json(nullptr);
        point["sent_bytes_per_second"] = tx.count ? json(tx.sum / static_cast<double>(tx.count)) : json(nullptr);
        points.push_back(std::move(point));
    }
    return {{"bucket_seconds", stride}, {"from", start}, {"to", end}, {"points", std::move(points)}};
}

}  // namespace

NetworkApi::NetworkApi(ThreadPool& pool, const std::unique_ptr<HistoryStore>& history,
                       std::mutex& history_mutex, Sources sources)
    : pool_(pool), history_(history), history_mutex_(history_mutex), sources_(std::move(sources)) {
    std::lock_guard lock(history_mutex_);
    if (history_) {
        try {
            const auto saved = saved_json(*history_, "preferences");
            if (saved.is_object()) settings_ = normalize_settings(saved, settings_);
        } catch (const RequestError&) {
            // A setting from a different version leaves the defaults in effect.
        } catch (const std::runtime_error&) {
            history_failed_ = true;
        }
    }
}

NetworkApi::~NetworkApi() {
    stop();
    if (job_) job_->wait();
}

const std::vector<std::string>& NetworkApi::methods() {
    static const std::vector<std::string> names{
        "network.snapshot", "network.usage", "network.rate_history", "network.connections",
        "network.configuration", "network.settings", "network.diagnostic", "network.cancel",
        "network.ping_start", "network.discovery_start", "network.wifi_read", "network.wifi_scan",
        "network.speed_start", "network.srum_refresh"};
    return names;
}

void NetworkApi::sample(std::span<const AdapterCounters> adapters, Clock::time_point now,
                        std::int64_t at, bool wants_connections) {
    auto sample = sampler_.sample(adapters, now, at);
    bool collect_connections = false;
    {
        std::lock_guard lock(mutex_);
        sampled_at_ = at;
        for (auto& row : sample.usage) {
            auto [existing, inserted] = pending_.try_emplace(std::pair{row.day, row.adapter}, row);
            if (!inserted) {
                existing->second.name = std::move(row.name);
                existing->second.received += row.received;
                existing->second.sent += row.sent;
                existing->second.observed_seconds += row.observed_seconds;
            }
        }
        sample.usage.clear();
        latest_ = std::move(sample);
        if (now >= next_write_) {
            if (next_write_ != Clock::time_point{}) save_usage(at);
            next_write_ = now + 60s;
        }
        if ((wants_connections || connections_requested_) && now >= next_connections_) {
            next_connections_ = now + 5s;
            connections_requested_ = false;
            collect_connections = true;
        }
    }
    if (collect_connections) {
        auto snapshot = sources_.connections();
        snapshot["sampled_at"] = at;
        std::lock_guard lock(mutex_);
        connections_ = std::move(snapshot);
    }
    if (now >= next_configuration_) {
        next_configuration_ = now + 60s;
        update_configuration(sources_.configuration(), at);
    }
}

void NetworkApi::save_usage(std::int64_t now) {
    std::lock_guard history_lock(history_mutex_);
    if (!history_) {
        pending_.clear();
        return;
    }
    try {
        std::vector<NetworkUsageRow> rows;
        rows.reserve(pending_.size());
        for (const auto& [key, row] : pending_) rows.push_back(row);
        history_->append_network(rows, local_network_day(now - 90 * day_seconds).key);
        pending_.clear();
        history_failed_ = false;
        if (settings_["cap_bytes"].is_null()) return;
        const auto today = local_network_day(now);
        const auto last_alert = saved_json(*history_, "cap_alert");
        if (last_alert.is_object() && last_alert.value("month", 0) == today.month) return;
        std::uint64_t used = 0;
        const auto selected = settings_["cap_adapters"].get<std::set<std::string>>();
        for (const auto& row : history_->network_usage(today.month * 100 + 1, today.key)) {
            if (selected.empty() || selected.contains(row.adapter)) {
                used += static_cast<std::uint64_t>(row.received) + static_cast<std::uint64_t>(row.sent);
            }
        }
        if (used >= settings_["cap_bytes"].get<std::uint64_t>()) {
            history_->set_network_setting("cap_alert", encode({{"month", today.month}, {"at", now},
                {"used_bytes", used}, {"cap_bytes", settings_["cap_bytes"]}}));
        }
    } catch (const std::runtime_error&) {
        history_failed_ = true;
        // Hold a short write outage in memory and make a longer gap visible.
        if (pending_.size() > 256) pending_.clear();
    }
}

json NetworkApi::totals(std::int64_t now) const {
    std::lock_guard history_lock(history_mutex_);
    const auto today = local_network_day(now);
    const auto first = (std::min)(today.month * 100 + 1, local_network_day(now - 6 * day_seconds).key);
    std::vector<NetworkUsageRow> stored;
    json alert = nullptr;
    if (history_) {
        stored = history_->network_usage(first, today.key);
        alert = saved_json(*history_, "cap_alert");
        if (!alert.is_object() || alert.value("month", 0) != today.month) alert = nullptr;
    }
    json daily = json::array();
    json adapters = json::array();
    const auto selected = settings_["cap_adapters"].get<std::set<std::string>>();
    std::map<std::string, NetworkUsageRow> by_adapter;
    std::map<int, NetworkUsageRow> by_day;
    std::uint64_t cap_used = 0, month_rx = 0, month_tx = 0;
    const auto merge = [&](const NetworkUsageRow& row) {
        if (row.day < first || row.day > today.key) return;
        auto& day = by_day[row.day];
        day.received += row.received;
        day.sent += row.sent;
        if (row.day / 100 != today.month) return;
        month_rx += static_cast<std::uint64_t>(row.received);
        month_tx += static_cast<std::uint64_t>(row.sent);
        if (selected.empty() || selected.contains(row.adapter))
            cap_used += static_cast<std::uint64_t>(row.received) + static_cast<std::uint64_t>(row.sent);
        auto& adapter = by_adapter[row.adapter];
        adapter.name = row.name;
        adapter.received += row.received;
        adapter.sent += row.sent;
        if (row.day == today.key) adapter.observed_seconds += row.observed_seconds;
    };
    for (const auto& row : stored) merge(row);
    for (const auto& [key, row] : pending_) merge(row);
    for (const auto& [day, row] : by_day) {
        daily.push_back({{"day", day}, {"received_bytes", row.received}, {"sent_bytes", row.sent}});
    }
    for (const auto& [id, row] : by_adapter) {
        adapters.push_back({{"id", id}, {"name", row.name}, {"month_received_bytes", row.received},
                            {"month_sent_bytes", row.sent}, {"observed_seconds_today", row.observed_seconds}});
    }
    const auto current = by_day.find(today.key);
    return {{"state", !history_ || history_failed_ ? "history_unavailable" : "ok"},
            {"scope", "observed_adapters"}, {"today", today.key}, {"month", today.month},
            {"today_received_bytes", current == by_day.end() ? json(nullptr) : json(current->second.received)},
            {"today_sent_bytes", current == by_day.end() ? json(nullptr) : json(current->second.sent)},
            {"month_received_bytes", month_rx}, {"month_sent_bytes", month_tx},
            {"cap_used_bytes", cap_used}, {"cap_bytes", settings_["cap_bytes"]}, {"cap_alert", std::move(alert)},
            {"elapsed_seconds_today", (std::max)(std::int64_t{0}, now - today.start)},
            {"adapters", std::move(adapters)}, {"days", std::move(daily)}};
}

void NetworkApi::update_configuration(json config, std::int64_t at) {
    std::lock_guard lock(mutex_);
    std::lock_guard history_lock(history_mutex_);
    config["sampled_at"] = at;
    const auto record = [&](const std::string& name, const std::string& digest) {
        if (!history_) return json(nullptr);
        try {
            auto state = saved_json(*history_, name);
            const bool had_baseline = state.is_object() && state.contains("fingerprint");
            if (!had_baseline || state["fingerprint"] != digest) {
                state = {{"fingerprint", digest}, {"changed_at", had_baseline ? json(at) : json(nullptr)}};
                history_->set_network_setting(name, encode(state));
            }
            return state.value("changed_at", json(nullptr));
        } catch (const std::runtime_error&) {
            return json(nullptr);
        }
    };
    if (config.value("dns_state", std::string{}) == "ok") {
        config["dns_changed_at"] = record("dns", fingerprint(encode(config["dns"])));
    }
    auto& hosts = config["hosts"];
    if (hosts.is_object()) {
        const auto state = hosts.value("state", std::string{});
        if (state == "ok" || state == "missing") {
            auto contents = hosts.value("contents", std::string{});
            hosts["changed_at"] = record("hosts", fingerprint(state + contents));
            if (hosts.contains("contents")) {
                // Windows may use a legacy encoding in this file. Keep the pipe JSON valid.
                hosts["contents"] = json::parse(encode(contents));
            }
        } else {
            hosts.erase("contents");
        }
    }
    configuration_ = std::move(config);
}

json NetworkApi::rates() const {
    std::lock_guard lock(mutex_);
    json rates = json::array();
    for (const auto& row : latest_.rates) {
        rates.push_back({{"id", row.adapter}, {"name", row.name},
                         {"received_bytes_per_second", row.received_per_second ? json(*row.received_per_second) : json(nullptr)},
                         {"sent_bytes_per_second", row.sent_per_second ? json(*row.sent_per_second) : json(nullptr)}});
    }
    return {{"sampled_at", sampled_at_ ? json(sampled_at_) : json(nullptr)},
            {"complete", latest_.complete}, {"adapters", std::move(rates)}};
}

json NetworkApi::connections() const {
    std::lock_guard lock(mutex_);
    return connections_;
}

std::optional<json> NetworkApi::updated_diagnostic() {
    std::lock_guard lock(mutex_);
    if (!diagnostic_changed_) return {};
    diagnostic_changed_ = false;
    return jobs_.at(active_kind_);
}

json NetworkApi::handle(const std::string& method, const json& params) {
    if (!params.is_object()) throw RequestError{"invalid_argument", "Expected an object"};
    if (method == "network.snapshot") return rates();
    std::lock_guard lock(mutex_);
    if (method == "network.usage") return totals(wall_seconds());
    if (method == "network.rate_history") {
        if (params.contains("range")) string_argument(params["range"], 3);
        std::lock_guard history_lock(history_mutex_);
        if (!history_) throw RequestError{"unavailable", "History is unavailable"};
        return rate_history(*history_, params);
    }
    if (method == "network.configuration") return configuration_;
    if (method == "network.connections") {
        std::optional<std::int64_t> pid, port;
        if (params.contains("pid")) pid = cap_integer(params["pid"], 0xffffffff);
        if (params.contains("port")) port = cap_integer(params["port"], 65535);
        connections_requested_ = true;
        auto result = connections_;
        auto& rows = result["rows"];
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto& row) {
            return (pid && row.at("pid") != *pid) || (port && row.at("local_port") != *port);
        }), rows.end());
        return result;
    }
    if (method == "network.settings") {
        if (params.empty()) return settings_;
        auto updated = normalize_settings(params, settings_);
        std::lock_guard history_lock(history_mutex_);
        if (!history_) throw RequestError{"unavailable", "Settings storage is unavailable"};
        history_->set_network_setting("preferences", encode(updated));
        settings_ = std::move(updated);
        if (active_kind_ == "speed" && !settings_["allow_speed_test"].get<bool>()) cancellation_.request_stop();
        return settings_;
    }
    if (method == "network.diagnostic") {
        const auto kind = params.contains("kind") ? string_argument(params["kind"], 16) : active_kind_;
        const auto item = jobs_.find(kind);
        return item == jobs_.end() ? json{{"state", "idle"}} : item->second;
    }
    if (method == "network.cancel") {
        if (!params.contains("id")) throw RequestError{"invalid_argument", "A diagnostic id is required"};
        const auto id = cap_integer(params["id"], job_id_);
        if (id != job_id_ || !job_ || job_->wait_for(0s) == std::future_status::ready)
            throw RequestError{"not_running", "That diagnostic is no longer running"};
        cancellation_.request_stop();
        return {{"id", id}, {"state", "cancelling"}};
    }
    if (method == "network.speed_start") {
        if (!settings_["allow_speed_test"].get<bool>()) throw RequestError{"disabled", "Enable the M-Lab test first"};
        if (params.value("consent", json(nullptr)) != "mlab_public_ip_v1")
            throw RequestError{"consent_required", "Confirm M-Lab publication of public IP and test data"};
        return start("speed", {});
    }
    if (method == "network.ping_start") {
        if (params.contains("router") && !params["router"].is_boolean())
            throw RequestError{"invalid_argument", "router must be a boolean"};
        const bool router = params.value("router", false);
        const auto address = params.contains("address") ? string_argument(params["address"], 45) : std::string{};
        if (!router && address.empty()) throw RequestError{"invalid_argument", "Choose the router or a numeric target"};
        const auto count = params.contains("samples") ? cap_integer(params["samples"], 60) : 6;
        return start("ping", {{"router", router}, {"address", address}, {"samples", count}});
    }
    if (method == "network.discovery_start") {
        if (!params.contains("adapter")) throw RequestError{"invalid_argument", "Choose a LAN adapter"};
        return start("discovery", {{"adapter", string_argument(params["adapter"], 64)}});
    }
    if (method == "network.wifi_read") return start("wifi", {{"scan", false}});
    if (method == "network.wifi_scan") return start("wifi", {{"scan", true}});
    if (method == "network.srum_refresh") {
        if (Clock::now() < srum_cached_until_) {
            auto result = jobs_.at("srum");
            result["cached"] = true;
            return result;
        }
        return start("srum", {});
    }
    throw RequestError{"unknown_method", "Unknown network request"};
}

json NetworkApi::start(const std::string& kind, const json& params) {
    if (stopped_) throw RequestError{"unavailable", "Service is shutting down"};
    if (job_ && job_->wait_for(0s) != std::future_status::ready)
        throw RequestError{"busy", "A network diagnostic is already running"};
    std::stop_source next;
    const auto stop_token = next.get_token();
    const auto id = job_id_ + 1;
    auto queued = pool_.try_submit([this, id, kind, params, stop_token] {
        const auto report = [&](json data) {
            std::lock_guard lock(mutex_);
            jobs_[kind] = {{"kind", kind}, {"id", id}, {"state", "running"}, {"progress", std::move(data)}};
            diagnostic_changed_ = true;
        };
        json result;
        try {
            if (!stop_token.stop_requested()) result = sources_.diagnostic(kind, params, stop_token, report);
        } catch (const std::exception&) {
            result = {{"state", "unavailable"}};
        }
        std::lock_guard lock(mutex_);
        const bool cancelled = stop_token.stop_requested();
        if (kind == "srum" && !cancelled && result.is_object() && result.value("state", std::string{}) == "ok")
            srum_cached_until_ = Clock::now() + 1h;
        jobs_[kind] = {{"kind", kind}, {"id", id}, {"state", cancelled ? "cancelled" : "finished"},
                       {"result", cancelled ? json(nullptr) : std::move(result)}};
        diagnostic_changed_ = true;
    });
    if (!queued) throw RequestError{"busy", "Workers are busy"};
    job_ = std::move(queued);
    cancellation_ = std::move(next);
    active_kind_ = kind;
    job_id_ = id;
    diagnostic_changed_ = true;
    return jobs_[kind] = {{"kind", kind}, {"id", id}, {"state", "running"}};
}

void NetworkApi::stop() {
    std::lock_guard lock(mutex_);
    stopped_ = true;
    cancellation_.request_stop();
}

void NetworkApi::flush() {
    std::lock_guard lock(mutex_);
    save_usage(wall_seconds());
}

}  // namespace pc::ipc
