#include "core/gpu_usage.h"

#include <algorithm>
#include <cctype>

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
