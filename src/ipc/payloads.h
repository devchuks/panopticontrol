#pragma once

// JSON shapes of the data the service publishes. Missing readings are JSON null, never 0,
// so the window can show "unavailable" instead of a wrong number.

#include "core/live_activity.h"
#include "core/process_monitor.h"
#include "core/reading_loop.h"
#include "core/system_source.h"

#include <cstdint>
#include <vector>

#include <nlohmann/json.hpp>

namespace pc::ipc {

// The service's own resource use, for the window's status bar.
struct ServiceStatus {
    std::uint64_t private_bytes = 0;
    double cpu_percent = 0.0;
    std::uint32_t handles = 0;
    std::uint32_t threads = 0;
    std::int64_t uptime_seconds = 0;
    std::uint32_t clients = 0;
};

nlohmann::json to_json(const Reading& reading);
nlohmann::json to_json(const SystemInfo& info);
// `gpu` adds "gpus" (adapter names) and, per process, "gpu_percent" (one value per adapter);
// without it they are null.
nlohmann::json processes_to_json(const ProcessPoll& poll, const ProcessGpuUse* gpu = nullptr);
nlohmann::json live_activity_to_json(const LiveSample& sample, std::string_view state,
                                     std::string_view watch, double seconds, std::int64_t sampled_at);
nlohmann::json process_history_to_json(const std::vector<ProcessMinute>& minutes);
nlohmann::json to_json(const ServiceStatus& status);

}  // namespace pc::ipc
