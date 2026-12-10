#include "core/gpu_usage.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace pc {
namespace {

// Index just past the run of digits starting at `from` (== from if there are none).
std::size_t digits_end(std::string_view s, std::size_t from) {
    while (from < s.size() && std::isdigit(static_cast<unsigned char>(s[from]))) {
        ++from;
    }
    return from;
}

}  // namespace

std::optional<std::string> gpu_adapter_key(std::string_view instance) {
    const auto luid = instance.find("luid_");
    if (luid == std::string_view::npos) {
        return std::nullopt;
    }
    const auto phys = instance.find("_phys_", luid);
    if (phys == std::string_view::npos) {
        return std::nullopt;
    }
    const auto end = digits_end(instance, phys + 6);
    if (end == phys + 6) {
        return std::nullopt;
    }
    return std::string(instance.substr(luid, end - luid));
}

std::map<std::uint32_t, std::map<std::string, double>> gpu_usage_by_process(
    const std::vector<std::pair<std::string, double>>& engine_values) {
    // pid -> adapter -> engine -> summed use (normally one instance each)
    std::map<std::uint32_t, std::map<std::string, std::map<std::string, double>>> engines;
    for (const auto& [name, value] : engine_values) {
        if (name.rfind("pid_", 0) != 0) {
            continue;
        }
        const auto pid_end = digits_end(name, 4);
        const auto adapter = gpu_adapter_key(name);
        const auto eng = name.find("_eng_");
        if (pid_end == 4 || pid_end - 4 > 9 || !adapter || eng == std::string::npos) {
            continue;
        }
        const auto eng_end = digits_end(name, eng + 5);
        if (eng_end == eng + 5) {
            continue;
        }
        const auto pid = static_cast<std::uint32_t>(std::stoul(name.substr(4, pid_end - 4)));
        engines[pid][*adapter][name.substr(eng + 5, eng_end - eng - 5)] += std::max(0.0, value);
    }
    std::map<std::uint32_t, std::map<std::string, double>> busy;
    for (const auto& [pid, adapters] : engines) {
        for (const auto& [adapter, by_engine] : adapters) {
            double top = 0;
            for (const auto& [engine, value] : by_engine) {
                top = std::max(top, value);
            }
            busy[pid][adapter] = std::min(top, 100.0);
        }
    }
    return busy;
}

std::map<std::string, double> gpu_usage_by_adapter(
    const std::vector<std::pair<std::string, double>>& engine_values) {
    // adapter key -> engine number -> summed use
    std::map<std::string, std::map<std::string, double>> engines;
    for (const auto& [name, value] : engine_values) {
        const auto adapter = gpu_adapter_key(name);
        const auto eng = name.find("_eng_");
        if (!adapter || eng == std::string::npos) {
            continue;
        }
        const auto end = digits_end(name, eng + 5);
        if (end == eng + 5) {
            continue;
        }
        engines[*adapter][name.substr(eng + 5, end - eng - 5)] += std::max(0.0, value);
    }
    std::map<std::string, double> busy;
    for (const auto& [adapter, by_engine] : engines) {
        double top = 0;
        for (const auto& [engine, value] : by_engine) {
            top = std::max(top, value);
        }
        busy[adapter] = std::min(top, 100.0);
    }
    return busy;
}

}  // namespace pc
