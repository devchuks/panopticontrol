#include "core/live_activity.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace pc {
namespace {

constexpr std::size_t max_watch_keys = 512;
constexpr std::size_t max_pending_writes = 1024;
constexpr std::size_t max_writers = 64;
constexpr std::uint64_t write_timeout = 5 * 10'000'000ull;

std::uint64_t& select_count(LiveCounts& counts, ActivityKind kind) {
    switch (kind) {
        case ActivityKind::sent: return counts.sent;
        case ActivityKind::received: return counts.received;
        case ActivityKind::read: return counts.read;
        case ActivityKind::written: return counts.written;
    }
    return counts.sent;
}

double activity_size(const LiveRow& row) {
    const auto& c = row.counts;
    return static_cast<double>(c.sent) + static_cast<double>(c.received) +
           static_cast<double>(c.read) + static_cast<double>(c.written);
}

}  // namespace

void LiveActivity::add(std::uint32_t pid, std::uint64_t at, ActivityKind kind, std::uint64_t bytes) {
    if (pid == 0 || at == 0 || bytes == 0) return;
    auto entry = buckets_.find(pid);
    if (entry == buckets_.end()) {
        if (buckets_.size() == live_process_limit) {
            partial_ = true;
            return;
        }
        entry = buckets_.try_emplace(pid).first;
        entry->second.first = at;
    }
    auto& bucket = entry->second;
    bucket.first = (std::min)(bucket.first, at);
    auto& count = select_count(bucket.counts, kind);
    const auto remaining = std::numeric_limits<std::uint64_t>::max() - count;
    if (bytes > remaining) partial_ = true;
    count += (std::min)(bytes, remaining);
}

void LiveActivity::lost() {
    partial_ = true;
    // Missing thread events can hide a TID reuse. Discard the interval's disk attribution.
    for (auto& entry : buckets_) {
        entry.second.counts.read = 0;
        entry.second.counts.written = 0;
    }
    if (watching_) {
        watch_partial_ = true;
        // A missed close or name event could make a reused kernel key look valid.
        watched_keys_.clear();
        pending_writes_.clear();
        completed_writes_.clear();
    }
}

LiveSample LiveActivity::take(std::span<const ProcessRow> processes, const ProcessGpuUse* gpu) {
    LiveSample result;
    if (gpu) result.gpus = gpu->adapters;
    std::map<std::uint32_t, const ProcessRow*> current;
    std::map<std::uint32_t, std::uint64_t> next_baseline;
    for (const auto& process : processes) {
        if (current.size() == live_process_limit) break;
        if (process.id.started) current.emplace(process.id.pid, &process);
        if (gpu && process.id.started) next_baseline.try_emplace(process.id.pid, process.id.started);

        LiveRow row{process.id, process.name, {}, {}};
        const auto b = buckets_.find(process.id.pid);
        const bool valid = b != buckets_.end() && process.id.started && b->second.first >= process.id.started;
        if (valid) {
            row.counts = b->second.counts;
            buckets_.erase(b);
        }
        if (gpu) {
            const auto previous = gpu_baseline_.find(process.id.pid);
            const auto usage = gpu->by_pid.find(process.id.pid);
            if (previous != gpu_baseline_.end() && previous->second == process.id.started &&
                usage != gpu->by_pid.end()) row.gpu = usage->second;
        }
        if (valid || row.gpu) result.rows.push_back(std::move(row));
    }
    result.partial = std::exchange(partial_, false) || !buckets_.empty();
    buckets_.clear();
    gpu_baseline_ = std::move(next_baseline);
    if (result.rows.size() > live_row_limit) {
        // A busy disk can crowd out every network user, and a renderer may have no I/O.
        // Keep each active column's leader before filling the remaining slots by total I/O.
        std::set<std::uint32_t> leaders;
        const auto keep_leader = [&](auto metric) {
            const auto leader = std::max_element(result.rows.begin(), result.rows.end(),
                [&](const LiveRow& a, const LiveRow& b) { return metric(a) < metric(b); });
            if (metric(*leader) > 0) leaders.insert(leader->id.pid);
        };
        keep_leader([](const LiveRow& row) { return row.counts.sent; });
        keep_leader([](const LiveRow& row) { return row.counts.received; });
        keep_leader([](const LiveRow& row) {
            return static_cast<double>(row.counts.sent) + static_cast<double>(row.counts.received);
        });
        keep_leader([](const LiveRow& row) { return row.counts.read; });
        keep_leader([](const LiveRow& row) { return row.counts.written; });
        for (std::size_t adapter = 0; adapter < result.gpus.size(); ++adapter) {
            keep_leader([adapter](const LiveRow& row) {
                return row.gpu && adapter < row.gpu->size() ? (*row.gpu)[adapter] : 0.0;
            });
        }
        const auto preferred = [&](const LiveRow& a, const LiveRow& b) {
            const bool a_leads = leaders.contains(a.id.pid);
            const bool b_leads = leaders.contains(b.id.pid);
            if (a_leads != b_leads) return a_leads;
            if (activity_size(a) != activity_size(b)) return activity_size(a) > activity_size(b);
            return a.id.pid < b.id.pid;
        };
        std::partial_sort(result.rows.begin(), result.rows.begin() + live_row_limit, result.rows.end(), preferred);
        result.rows.resize(live_row_limit);
        result.partial = true;
    }
    for (const auto& write : completed_writes_) {
        const auto entry = current.find(write.pid);
        if (entry == current.end() || write.at < entry->second->id.started) {
            watch_partial_ = true;
            continue;
        }
        const auto& owner = *entry->second;
        auto writer = writers_.find(owner.id);
        if (writer == writers_.end()) {
            if (writers_.size() == max_writers) {
                watch_partial_ = true;
                continue;
            }
            writer = writers_.try_emplace(owner.id, LiveWriter{owner.id, owner.name, 0}).first;
        }
        ++writer->second.writes;
    }
    completed_writes_.clear();
    result.watch_partial = watch_partial_;
    for (const auto& entry : writers_) result.writers.push_back(entry.second);
    return result;
}

void LiveActivity::begin_watch() {
    end_watch();
    completed_writes_.clear();
    writers_.clear();
    watch_partial_ = false;
    watching_ = true;
}

void LiveActivity::end_watch() {
    watching_ = false;
    watched_keys_.clear();
    pending_writes_.clear();
}

void LiveActivity::file_name(std::uint64_t key, bool matches) {
    if (!watching_ || key == 0) return;
    if (!matches) {
        watched_keys_.erase(key);
    } else if (watched_keys_.size() < max_watch_keys) {
        watched_keys_.insert(key);
    } else {
        watch_partial_ = true;
    }
}

void LiveActivity::file_write(std::uint64_t key, std::uint64_t request, std::uint32_t pid, std::uint64_t at) {
    if (!watching_ || !request || !pid || !watched_keys_.contains(key)) return;
    if (pending_writes_.size() == max_pending_writes) {
        watch_partial_ = true;
        return;
    }
    pending_writes_.insert_or_assign(request, PendingWrite{pid, at});
}

void LiveActivity::file_complete(std::uint64_t request, std::uint64_t at, bool success) {
    auto entry = pending_writes_.find(request);
    if (entry == pending_writes_.end() || at < entry->second.at) return;
    if (success && at - entry->second.at <= write_timeout && completed_writes_.size() < max_pending_writes) {
        completed_writes_.push_back(entry->second);
    } else if (success) {
        watch_partial_ = true;
    }
    pending_writes_.erase(entry);
}

void LiveActivity::expire_writes(std::uint64_t now) {
    const auto expired = std::erase_if(pending_writes_, [now](const auto& entry) {
        return now > entry.second.at && now - entry.second.at > write_timeout;
    });
    if (expired) watch_partial_ = true;
}

}  // namespace pc
