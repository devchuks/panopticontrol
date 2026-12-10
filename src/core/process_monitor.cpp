#include "core/process_monitor.h"

#include <algorithm>
#include <utility>

namespace pc {
namespace {

std::vector<ProcessRow> order_tree(std::map<std::uint32_t, ProcessRow>& processes) {
    std::map<std::uint32_t, std::vector<std::uint32_t>> children;
    std::vector<std::uint32_t> roots;
    for (auto& [pid, row] : processes) {
        const auto parent = processes.find(row.parent);
        if (row.id.started && parent != processes.end() && parent->second.id.started &&
            parent->second.id.started < row.id.started) {
            children[row.parent].push_back(pid);
        } else {
            roots.push_back(pid);
            row.parent = 0;
        }
    }

    std::vector<std::pair<std::uint32_t, std::size_t>> pending;
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
        pending.emplace_back(*it, 0);
    }
    std::vector<ProcessRow> ordered;
    ordered.reserve(processes.size());
    while (!pending.empty()) {
        const auto [pid, depth] = pending.back();
        pending.pop_back();
        auto& row = processes.at(pid);
        row.depth = depth;
        ordered.push_back(std::move(row));
        if (const auto descendants = children.find(pid); descendants != children.end()) {
            const auto& ids = descendants->second;
            for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
                pending.emplace_back(*it, depth + 1);
            }
        }
    }
    return ordered;
}

template <typename Number>
void retain_peak(std::optional<Number>& peak, std::optional<Number> current) {
    if (current && (!peak || *current > *peak)) {
        peak = current;
    }
}

}  // namespace

ProcessPoll ProcessMonitor::poll() {
    auto list = source_.snapshot();
    if (!list) {
        previous_.clear();
        captured_.reset();
        return {};
    }

    ProcessPoll result;
    const auto utc = std::chrono::floor<std::chrono::minutes>(list->wall_time);
    const auto start = std::chrono::duration_cast<std::chrono::seconds>(utc.time_since_epoch()).count();
    if (minute_ && start != *minute_) {
        result.completed = flush();
    }
    minute_ = start;

    const double seconds = captured_
        ? std::chrono::duration<double>(list->captured_at - *captured_).count()
        : 0;
    const double machine_time = seconds * static_cast<double>(list->logical_cpus) * 10'000'000.0;
    std::map<std::uint32_t, Tracked> tracked;
    std::map<std::uint32_t, ProcessRow> rows;
    for (const auto& input : list->items) {
        if (rows.size() >= max_processes) {
            break;
        }
        const ProcessId id{input.pid, input.started.value_or(0)};
        const auto prior = previous_.find(id.pid);
        const bool same = id.started && prior != previous_.end() && prior->second.id == id;
        std::optional<double> cpu;
        if (same && machine_time > 0 && input.cpu_time && prior->second.cpu_time &&
            *input.cpu_time >= *prior->second.cpu_time) {
            cpu = std::min(100.0, 100.0 * static_cast<double>(
                *input.cpu_time - *prior->second.cpu_time) / machine_time);
        }
        const auto signature = same ? prior->second.signature
                                    : ProcessSignature{id.started ? SignatureStatus::pending
                                                                  : SignatureStatus::unavailable, {}};
        ProcessUsage usage{id, input.name, cpu, input.ram_bytes};
        rows.try_emplace(id.pid, ProcessRow{usage, input.parent, 0, signature, input.path});
        if (!id.started) {
            continue;
        }
        tracked.try_emplace(id.pid, Tracked{id, input.cpu_time, signature});
        if (!cpu && !input.ram_bytes) {
            continue;
        }
        const auto previous_peak = peaks_.find(id);
        if (previous_peak != peaks_.end()) {
            retain_peak(previous_peak->second.cpu_percent, cpu);
            retain_peak(previous_peak->second.ram_bytes, input.ram_bytes);
        } else if (peaks_.size() < max_processes) {
            peaks_.emplace(id, std::move(usage));
        }
    }
    previous_ = std::move(tracked);
    captured_ = list->captured_at;
    result.tree = order_tree(rows);
    return result;
}

std::optional<ProcessMinute> ProcessMonitor::flush() {
    if (!minute_) {
        return std::nullopt;
    }
    ProcessMinute result{*minute_, {}};
    const auto append_leaders = [&](auto metric) {
        std::vector<const ProcessUsage*> candidates;
        for (const auto& [id, process] : peaks_) {
            if (process.*metric) {
                candidates.push_back(&process);
            }
        }
        const auto count = std::min(candidates.size(), leaders_per_metric);
        std::partial_sort(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(count),
                          candidates.end(), [&](const ProcessUsage* left, const ProcessUsage* right) {
            const auto& a = left->*metric;
            const auto& b = right->*metric;
            return a != b ? a > b : left->id < right->id;
        });
        for (std::size_t i = 0; i < count; ++i) {
            const auto* candidate = candidates[i];
            const auto already = [&](const auto& row) { return row.id == candidate->id; };
            if (std::none_of(result.leaders.begin(), result.leaders.end(), already)) {
                result.leaders.push_back(*candidate);
            }
        }
    };
    append_leaders(&ProcessUsage::cpu_percent);
    append_leaders(&ProcessUsage::ram_bytes);
    peaks_.clear();
    minute_.reset();
    return result;
}

std::optional<ProcessId> ProcessMonitor::next_signature() const {
    for (const auto& [pid, row] : previous_) {
        if (row.signature.status == SignatureStatus::pending) {
            return row.id;
        }
    }
    return std::nullopt;
}

void ProcessMonitor::accept_signature(ProcessId id, ProcessSignature result) {
    const auto found = previous_.find(id.pid);
    if (found != previous_.end() && found->second.id == id) {
        found->second.signature = std::move(result);
    }
}

}  // namespace pc
