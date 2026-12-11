#pragma once

#include "core/system_source.h"

#include <functional>
#include <span>

namespace pc {

struct NetworkDay {
    int key;          // YYYYMMDD in the system's local calendar
    int month;        // YYYYMM
    std::int64_t start;
    std::int64_t end;
};

struct NetworkUsageRow {
    int day;
    std::string adapter;
    std::string name;
    std::int64_t received = 0;
    std::int64_t sent = 0;
    std::int64_t observed_seconds = 0;
};

struct NetworkAdapterRate {
    std::string adapter;
    std::string name;
    std::optional<double> received_per_second;
    std::optional<double> sent_per_second;
};

struct NetworkSample {
    std::vector<NetworkAdapterRate> rates;
    std::vector<NetworkUsageRow> usage;
    bool complete = false;
};

using NetworkCalendar = std::function<NetworkDay(std::int64_t)>;
NetworkDay local_network_day(std::int64_t epoch_seconds);

// Takes one sample per timer tick. An invalid interval establishes a new baseline.
class NetworkUsage {
public:
    explicit NetworkUsage(NetworkCalendar calendar = local_network_day);
    NetworkSample sample(std::span<const AdapterCounters> adapters,
                         std::chrono::steady_clock::time_point monotonic,
                         std::int64_t wall_seconds);

private:
    NetworkCalendar calendar_;
    std::vector<AdapterCounters> previous_;
    std::chrono::steady_clock::time_point previous_time_{};
    std::optional<std::int64_t> previous_wall_;
};

}  // namespace pc
