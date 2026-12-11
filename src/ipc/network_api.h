#pragma once

#include "core/history_store.h"
#include "core/thread_pool.h"

#include <nlohmann/json.hpp>

#include <memory>
#include <mutex>
#include <stop_token>
#include <string_view>

namespace pc::ipc {

class NetworkApi {
public:
    using Report = std::function<void(nlohmann::json)>;
    struct Sources {
        std::function<nlohmann::json()> connections;
        std::function<nlohmann::json()> configuration;
        std::function<nlohmann::json(std::string_view, const nlohmann::json&,
                                     std::stop_token, const Report&)> diagnostic;
    };
    static constexpr auto topic = "network";
    static constexpr auto connections_topic = "network.connections";
    static constexpr auto diagnostic_topic = "network.diagnostic";

    NetworkApi(ThreadPool& pool, const std::unique_ptr<HistoryStore>& history,
               std::mutex& history_mutex, Sources sources);
    ~NetworkApi();
    static const std::vector<std::string>& methods();
    nlohmann::json handle(const std::string& method, const nlohmann::json& params);

    void sample(std::span<const AdapterCounters> adapters, std::chrono::steady_clock::time_point now,
                std::int64_t wall_seconds, bool wants_connections);
    nlohmann::json rates() const;
    nlohmann::json connections() const;
    std::optional<nlohmann::json> updated_diagnostic();
    void stop();
    void flush();

private:
    nlohmann::json start(const std::string& kind, const nlohmann::json& params);
    nlohmann::json totals(std::int64_t now) const;
    void save_usage(std::int64_t now);
    void update_configuration(nlohmann::json config, std::int64_t now);

    ThreadPool& pool_;
    const std::unique_ptr<HistoryStore>& history_;
    std::mutex& history_mutex_;
    Sources sources_;
    NetworkUsage sampler_;
    mutable std::mutex mutex_;
    NetworkSample latest_;
    std::map<std::pair<int, std::string>, NetworkUsageRow> pending_;
    std::int64_t sampled_at_ = 0;
    std::chrono::steady_clock::time_point next_connections_{}, next_configuration_{}, next_write_{};
    nlohmann::json connections_ = {{"state", "pending"}, {"rows", nlohmann::json::array()}};
    nlohmann::json configuration_ = {{"state", "pending"}};
    nlohmann::json settings_ = {{"cap_bytes", nullptr}, {"cap_adapters", nlohmann::json::array()},
                                {"allow_speed_test", false}};
    bool connections_requested_ = false;
    bool history_failed_ = false;
    bool stopped_ = false;
    std::stop_source cancellation_;
    std::optional<std::future<void>> job_;
    std::int64_t job_id_ = 0;
    std::string active_kind_;
    std::map<std::string, nlohmann::json> jobs_;
    std::chrono::steady_clock::time_point srum_cached_until_{};
    bool diagnostic_changed_ = false;
};

}  // namespace pc::ipc
