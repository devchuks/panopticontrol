#pragma once

#include "core/health.h"
#include "core/history_store.h"
#include "core/space_history.h"
#include "core/stop_signal.h"
#include "core/thread_pool.h"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>

namespace pc::ipc {

class HealthApi {
public:
    using Collector = std::function<HealthBatch(std::string_view, const HealthSourceState&, std::int64_t)>;
    using Clock = std::function<std::int64_t()>;
    using LiveSample = std::function<nlohmann::json()>;
    using Warn = std::function<void(const std::string&)>;

    HealthApi(ThreadPool& pool, StopSignal& stop, const std::unique_ptr<HistoryStore>& history,
              std::mutex& history_mutex, const SpaceHistory* space, Collector collect, Clock now,
              LiveSample live, Warn warn);

    ~HealthApi();

    static const std::array<std::string, 14>& methods();
    bool handles(const std::string& method) const;
    nlohmann::json handle(const std::string& method, const nlohmann::json& params);

    // Main service timer. At most one collector runs or waits in the shared pool.
    void tick();
    bool security_active() const;
    bool slowdown_active() const;

private:
    HistoryStore& store() const;
    void request_probe(const std::string& source, const HealthSourceState& state, std::int64_t interval);
    void collect(std::string source);
    nlohmann::json evidence(HistoryStore& history, std::int64_t at, std::int64_t radius);
    nlohmann::json summary(HistoryStore& history, std::int64_t from, std::int64_t to);

    ThreadPool& pool_;
    StopSignal& stop_;
    const std::unique_ptr<HistoryStore>& history_;
    std::mutex& history_mutex_;
    const SpaceHistory* space_;
    Collector collect_;
    Clock now_;
    LiveSample live_;
    Warn warn_;
    std::mutex requested_mutex_;
    std::set<std::string> requested_;
    std::string active_request_;
    std::array<std::chrono::steady_clock::time_point, 10> next_{};
    std::optional<std::future<void>> pending_;
    std::atomic<std::int64_t> security_until_{0};
    std::atomic<std::int64_t> slowdown_until_{0};
};

}  // namespace pc::ipc
