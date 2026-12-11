#include "core/network.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <limits>
#include <utility>

namespace pc {
namespace {

using namespace std::chrono_literals;

std::string adapter_key(const AdapterCounters& adapter) {
    return adapter.persistent_id.empty() ? std::to_string(adapter.id) : adapter.persistent_id;
}

std::int64_t portion(std::int64_t bytes, std::int64_t seconds, std::int64_t total_seconds) {
    return (bytes / total_seconds) * seconds + (bytes % total_seconds) * seconds / total_seconds;
}

}  // namespace

NetworkDay local_network_day(std::int64_t epoch_seconds) {
    const auto instant = static_cast<std::time_t>(epoch_seconds);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &instant) != 0) return {};
#else
    if (!localtime_r(&instant, &local)) return {};
#endif
    const int month = (local.tm_year + 1900) * 100 + local.tm_mon + 1;
    const int key = month * 100 + local.tm_mday;
    local.tm_hour = local.tm_min = local.tm_sec = 0;
    local.tm_isdst = -1;
    const auto start = std::mktime(&local);
    ++local.tm_mday;
    local.tm_isdst = -1;
    const auto end = std::mktime(&local);
    return {key, month, start, end};
}

NetworkUsage::NetworkUsage(NetworkCalendar calendar) : calendar_(std::move(calendar)) {}

NetworkSample NetworkUsage::sample(std::span<const AdapterCounters> adapters,
                                   std::chrono::steady_clock::time_point monotonic,
                                   std::int64_t wall_seconds) {
    const auto elapsed = monotonic - previous_time_;
    const auto wall_elapsed = previous_wall_ ? wall_seconds - *previous_wall_ : 0;
    const double seconds = std::chrono::duration<double>(elapsed).count();
    const bool continuous = previous_wall_ && elapsed > 0s && elapsed <= 20s &&
                            wall_elapsed >= 0 && std::abs(static_cast<double>(wall_elapsed) - seconds) < 2;
    const auto today = calendar_(wall_seconds);
    const auto before = continuous ? calendar_(*previous_wall_) : today;
    NetworkSample result;
    result.complete = continuous && !adapters.empty() && adapters.size() == previous_.size();
    result.rates.reserve(adapters.size());
    for (const auto& adapter : adapters) {
        NetworkAdapterRate rate{adapter_key(adapter), adapter.name, {}, {}};
        const auto prior = std::find_if(previous_.begin(), previous_.end(), [&](const auto& old) {
            return old.id == adapter.id && old.persistent_id == adapter.persistent_id;
        });
        if (!continuous || prior == previous_.end() || adapter.received < prior->received ||
            adapter.sent < prior->sent || today.key == 0) {
            result.complete = false;
            result.rates.push_back(std::move(rate));
            continue;
        }
        const auto received = adapter.received - prior->received;
        const auto sent = adapter.sent - prior->sent;
        constexpr auto max_bytes = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
        if (received > max_bytes || sent > max_bytes) {
            result.complete = false;
            result.rates.push_back(std::move(rate));
            continue;
        }
        rate.received_per_second = static_cast<double>(received) / seconds;
        rate.sent_per_second = static_cast<double>(sent) / seconds;
        NetworkUsageRow current{today.key, rate.adapter, rate.name, static_cast<std::int64_t>(received),
                                static_cast<std::int64_t>(sent), wall_elapsed};
        if (before.key != today.key) {
            if (today.start < *previous_wall_ || today.start > wall_seconds || today.start != before.end) {
                result.complete = false;
                rate.received_per_second.reset();
                rate.sent_per_second.reset();
                result.rates.push_back(std::move(rate));
                continue;
            }
            const auto first_seconds = today.start - *previous_wall_;
            NetworkUsageRow first{before.key, rate.adapter, rate.name,
                                  portion(current.received, first_seconds, wall_elapsed),
                                  portion(current.sent, first_seconds, wall_elapsed), first_seconds};
            current.received -= first.received;
            current.sent -= first.sent;
            current.observed_seconds -= first.observed_seconds;
            result.usage.push_back(std::move(first));
        }
        result.usage.push_back(std::move(current));
        result.rates.push_back(std::move(rate));
    }
    previous_.assign(adapters.begin(), adapters.end());
    previous_time_ = monotonic;
    previous_wall_ = wall_seconds;
    return result;
}

}  // namespace pc
