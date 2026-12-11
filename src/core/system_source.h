#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pc {

struct CpuTimes {
    std::uint64_t idle;
    std::uint64_t kernel;
    std::uint64_t user;
};

struct MemoryReading {
    std::uint64_t used;
    std::uint64_t total;
};

struct AdapterCounters {
    std::uint64_t id;
    std::string name;
    std::uint64_t received;
    std::uint64_t sent;
    std::string persistent_id{};
};

// One graphics adapter. Usage needs two counter readings, so it is empty on the first sample.
struct GpuReading {
    std::string name;
    std::optional<double> usage_percent;
    std::optional<std::uint64_t> dedicated_used;  // its own video memory in use, bytes
    std::uint64_t dedicated_total = 0;
};

// How much of each GPU every process uses (busy %, Task Manager's way), one value per adapter in
// the same order as RawReadings::gpus. Processes without an entry use none.
struct ProcessGpuUse {
    std::vector<std::string> adapters;
    std::map<std::uint32_t, std::vector<double>> by_pid;
};

struct RawReadings {
    std::chrono::steady_clock::time_point captured_at;
    std::chrono::system_clock::time_point wall_time;
    std::optional<CpuTimes> cpu;
    std::optional<MemoryReading> memory;
    std::optional<unsigned> battery_percent;
    // Empty if there are no active adapters or enumeration failed.
    std::vector<AdapterCounters> adapters;
    std::vector<GpuReading> gpus;
    std::optional<ProcessGpuUse> process_gpus;  // empty if the GPU counters aren't available
};

struct SystemInfo {
    std::string cpu;
    unsigned logical_cpus = 0;
    std::optional<MemoryReading> memory;
    std::string bios;
    std::vector<std::string> graphics;
    std::vector<std::string> displays;
    std::vector<std::string> audio;
};

class SystemSource {
public:
    virtual ~SystemSource() = default;
    virtual RawReadings sample() = 0;
    virtual SystemInfo system_info() = 0;
};

}  // namespace pc
