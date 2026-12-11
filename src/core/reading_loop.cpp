#include "core/reading_loop.h"

#include <algorithm>
#include <utility>

namespace pc {
namespace {

std::optional<double> cpu_percent(const CpuTimes& before, const CpuTimes& after) {
    if (after.kernel < before.kernel || after.user < before.user || after.idle < before.idle) {
        return std::nullopt;
    }
    // Windows includes idle time in kernel time.
    const double total = static_cast<double>(after.kernel - before.kernel) +
                         static_cast<double>(after.user - before.user);
    const double idle = static_cast<double>(after.idle - before.idle);
    if (total == 0 || idle > total) {
        return std::nullopt;
    }
    return 100 * (total - idle) / total;
}

void add(MinuteBucket& minute, Metric metric, std::optional<double> value) {
    if (value) {
        auto& total = minute.metrics[metric_index(metric)];
        total.sum += *value;
        ++total.count;
    }
}

}  // namespace

PollResult ReadingLoop::poll() {
    return poll(source_.sample());
}

PollResult ReadingLoop::poll(RawReadings raw) {
    PollResult result;
    auto& reading = result.current;
    reading.memory = raw.memory;
    reading.battery_percent = raw.battery_percent;
    reading.gpus = raw.gpus;
    reading.process_gpus = raw.process_gpus;

    const double elapsed = previous_ ? std::chrono::duration<double>(
                                          raw.captured_at - previous_->captured_at).count()
                                     : 0;
    if (elapsed > 0 && raw.cpu && previous_->cpu) {
        reading.cpu_percent = cpu_percent(*previous_->cpu, *raw.cpu);
    }

    double receive = 0;
    double send = 0;
    std::size_t valid_adapters = 0;
    reading.adapters.reserve(raw.adapters.size());
    for (const auto& adapter : raw.adapters) {
        NetworkRate rate{adapter.name, std::nullopt, std::nullopt};
        if (elapsed > 0) {
            const auto& baseline = previous_->adapters;
            const auto prior = std::find_if(baseline.begin(), baseline.end(),
                                            [&](const auto& old) { return old.id == adapter.id; });
            if (prior != baseline.end() && adapter.received >= prior->received &&
                adapter.sent >= prior->sent) {
                rate.receive_bytes_per_second = static_cast<double>(adapter.received - prior->received) / elapsed;
                rate.send_bytes_per_second = static_cast<double>(adapter.sent - prior->sent) / elapsed;
                receive += *rate.receive_bytes_per_second;
                send += *rate.send_bytes_per_second;
                ++valid_adapters;
            }
        }
        reading.adapters.push_back(std::move(rate));
    }
    // An unknown adapter rate makes the total incomplete for this tick.
    if (valid_adapters != 0 && valid_adapters == raw.adapters.size()) {
        reading.receive_bytes_per_second = receive;
        reading.send_bytes_per_second = send;
    }

    const auto utc_minute = std::chrono::floor<std::chrono::minutes>(raw.wall_time);
    const auto start = std::chrono::duration_cast<std::chrono::seconds>(utc_minute.time_since_epoch()).count();
    if (!minute_ || minute_->start != start) {
        result.completed = std::exchange(minute_, MinuteBucket{start});
    }
    add(*minute_, Metric::cpu, reading.cpu_percent);
    if (reading.memory) {
        add(*minute_, Metric::memory_used, static_cast<double>(reading.memory->used));
    }
    if (reading.battery_percent) {
        add(*minute_, Metric::battery, static_cast<double>(*reading.battery_percent));
    }
    add(*minute_, Metric::receive, reading.receive_bytes_per_second);
    add(*minute_, Metric::send, reading.send_bytes_per_second);
    previous_ = std::move(raw);
    return result;
}

std::optional<MinuteBucket> ReadingLoop::flush() {
    return std::exchange(minute_, std::nullopt);
}

}  // namespace pc
