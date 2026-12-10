#include "core/budget.h"

#include <algorithm>

#include <cstdio>

namespace pc {

namespace {

constexpr double mb = 1024.0 * 1024.0;

const char* resource_name(Resource r) {
    switch (r) {
    case Resource::memory: return "memory";
    case Resource::cpu: return "cpu";
    case Resource::handles: return "handles";
    case Resource::threads: return "threads";
    case Resource::data_dir: return "data folder";
    }
    return "?";
}

}  // namespace

std::string describe(const Violation& v) {
    char buf[768];  // a double printed with %f can be over 300 characters
    switch (v.resource) {
    case Resource::memory:
    case Resource::data_dir:
        std::snprintf(buf, sizeof buf, "%s %.1f MB over limit %.1f MB", resource_name(v.resource),
                      v.value / mb, v.limit / mb);
        break;
    case Resource::cpu:
        std::snprintf(buf, sizeof buf, "cpu %.1f%% over limit %.1f%%", v.value, v.limit);
        break;
    default:
        std::snprintf(buf, sizeof buf, "%s %.0f over limit %.0f", resource_name(v.resource),
                      v.value, v.limit);
        break;
    }
    return buf;
}

std::vector<Violation> find_violations(const Usage& u, const Limits& l) {
    std::vector<Violation> out;
    // The file list's memory (up to its allowance) is judged by its own limit, not this one.
    const std::uint64_t list = std::min(u.file_index_bytes, l.max_file_index_bytes);
    const std::uint64_t rest = u.private_bytes > list ? u.private_bytes - list : 0;
    if (rest > l.max_private_bytes) {
        out.push_back({Resource::memory, static_cast<double>(rest),
                       static_cast<double>(l.max_private_bytes)});
    }
    if (u.cpu_percent > l.max_cpu_percent) {
        out.push_back({Resource::cpu, u.cpu_percent, l.max_cpu_percent});
    }
    if (u.handles > l.max_handles) {
        out.push_back({Resource::handles, static_cast<double>(u.handles),
                       static_cast<double>(l.max_handles)});
    }
    if (u.threads > l.max_threads) {
        out.push_back({Resource::threads, static_cast<double>(u.threads),
                       static_cast<double>(l.max_threads)});
    }
    if (u.data_dir_bytes > l.max_data_dir_bytes) {
        out.push_back({Resource::data_dir, static_cast<double>(u.data_dir_bytes),
                       static_cast<double>(l.max_data_dir_bytes)});
    }
    return out;
}

Verdict BudgetJudge::judge(const Usage& usage) {
    Verdict verdict;
    bool cpu_over = false;
    for (const Violation& v : find_violations(usage, limits_)) {
        if (v.resource == Resource::cpu) {
            cpu_over = true;
            if (cpu_strikes_ + 1 >= limits_.cpu_strikes_to_stop) {
                verdict.reasons.push_back(v);
            } else {
                verdict.warnings.push_back(v);
            }
        } else {
            verdict.reasons.push_back(v);
        }
    }
    // A normal CPU reading resets the count: only a long, unbroken stretch counts.
    cpu_strikes_ = cpu_over ? cpu_strikes_ + 1 : 0;
    verdict.stop = !verdict.reasons.empty();
    return verdict;
}

}  // namespace pc
