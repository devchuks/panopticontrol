#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pc {

// Windows' GPU performance counters name each instance after the adapter, e.g.
//   "pid_1234_luid_0x00000000_0x0000d1b3_phys_0_eng_3_engtype_videodecode"   (GPU Engine)
//   "luid_0x00000000_0x0000d1b3_phys_0"                                       (GPU Adapter Memory)
// Returns the "luid_..._phys_N" part, or nothing if the name doesn't have one.
std::optional<std::string> gpu_adapter_key(std::string_view instance);

// Busy percentage per adapter from "GPU Engine\Utilization Percentage" values, the way Task
// Manager shows it: each engine's use is summed over processes, and an adapter is as busy as its
// busiest engine (3D, copy, video decode...). Capped at 100. Names without an adapter are skipped.
std::map<std::string, double> gpu_usage_by_adapter(
    const std::vector<std::pair<std::string, double>>& engine_values);

// The same, per process: pid -> adapter key -> busiest engine %, from the "pid_N_..." instances.
// This is Task Manager's per-process "GPU" column, split by graphics chip.
std::map<std::uint32_t, std::map<std::string, double>> gpu_usage_by_process(
    const std::vector<std::pair<std::string, double>>& engine_values);

}  // namespace pc
