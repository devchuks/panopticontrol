#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pc {

inline constexpr std::size_t health_batch_limit = 512;
inline constexpr std::size_t health_page_limit = 100;
inline constexpr std::size_t health_event_limit = 10'000;
inline constexpr std::size_t health_bookmark_limit = 1'000;
inline constexpr std::size_t health_snapshot_bytes = 512 * 1024;
inline constexpr std::int64_t health_retention_seconds = 90 * 86400;

struct HealthEvent {
    std::int64_t time = 0;
    std::string key;
    std::string kind;
    std::string provider;
    std::optional<std::int64_t> code;
    std::string title;
    std::string detail;
    nlohmann::json facts = nlohmann::json::object();
};

struct HealthCursor {
    std::int64_t time;
    std::int64_t id;
};

struct HealthRecord {
    std::int64_t id = 0;
    std::string source;
    HealthEvent event;
};

struct HealthPage {
    std::vector<HealthRecord> records;
    std::optional<HealthCursor> next;
};

struct HealthSourceState {
    std::string name;
    std::string state;
    std::int64_t attempted_at = 0;
    std::optional<std::int64_t> observed_at;
    std::string cursor;
    nlohmann::json data;
};

// An absent cursor or data leaves the previous value intact. A partial result can contribute
// events without replacing the complete inventory used for the next comparison.
struct HealthBatch {
    std::string source;
    std::string state;
    std::int64_t checked_at = 0;
    std::optional<std::string> cursor;
    std::optional<nlohmann::json> data;
    std::vector<HealthEvent> events;
};

std::string_view health_kind_label(std::string_view kind);
std::string_view explain_health_event(std::string_view provider, std::int64_t code);
std::vector<HealthEvent> inventory_changes(const nlohmann::json& before, const nlohmann::json& after,
                                           std::string_view kind, std::int64_t observed_at);
std::string health_report(const nlohmann::json& counts, const std::vector<HealthRecord>& records,
                          bool include_private);

}  // namespace pc
