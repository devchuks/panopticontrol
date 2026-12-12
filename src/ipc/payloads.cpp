#include "ipc/payloads.h"

namespace pc::ipc {

using nlohmann::json;

namespace {

template <class T>
json optional_value(const std::optional<T>& v) {
    return v ? json(*v) : json(nullptr);
}

const char* signature_name(SignatureStatus s) {
    switch (s) {
    case SignatureStatus::pending: return "pending";
    case SignatureStatus::signed_file: return "signed";
    case SignatureStatus::unsigned_file: return "unsigned";
    case SignatureStatus::store_app: return "store";
    case SignatureStatus::unavailable: return "unavailable";
    }
    return "unavailable";
}

json memory_json(const std::optional<MemoryReading>& m) {
    if (!m) {
        return nullptr;
    }
    return json{{"used", m->used}, {"total", m->total}};
}

json usage_json(const ProcessUsage& p) {
    return json{{"pid", p.id.pid},
                {"started", p.id.started},
                {"name", p.name},
                {"cpu_percent", optional_value(p.cpu_percent)},
                {"ram_bytes", optional_value(p.ram_bytes)}};
}

}  // namespace

json to_json(const Reading& r) {
    json adapters = json::array();
    for (const auto& a : r.adapters) {
        adapters.push_back({{"name", a.name},
                            {"receive_bytes_per_second", optional_value(a.receive_bytes_per_second)},
                            {"send_bytes_per_second", optional_value(a.send_bytes_per_second)}});
    }
    json gpus = json::array();
    for (const auto& g : r.gpus) {
        gpus.push_back({{"name", g.name},
                        {"usage_percent", optional_value(g.usage_percent)},
                        {"dedicated_used", optional_value(g.dedicated_used)},
                        {"dedicated_total", g.dedicated_total}});
    }
    return json{{"cpu_percent", optional_value(r.cpu_percent)},
                {"memory", memory_json(r.memory)},
                {"battery_percent", optional_value(r.battery_percent)},
                {"receive_bytes_per_second", optional_value(r.receive_bytes_per_second)},
                {"send_bytes_per_second", optional_value(r.send_bytes_per_second)},
                {"adapters", adapters},
                {"gpus", gpus}};
}

json to_json(const SystemInfo& info) {
    return json{{"cpu", info.cpu},
                {"logical_cpus", info.logical_cpus},
                {"memory", memory_json(info.memory)},
                {"bios", info.bios},
                {"graphics", info.graphics},
                {"displays", info.displays},
                {"audio", info.audio}};
}

json processes_to_json(const ProcessPoll& poll, const ProcessGpuUse* gpu) {
    json rows = json::array();
    const std::vector<double> idle = gpu ? std::vector<double>(gpu->adapters.size(), 0.0) : std::vector<double>{};
    for (const auto& row : poll.tree) {
        json j = usage_json(row);
        if (gpu) {
            const auto found = gpu->by_pid.find(row.id.pid);
            j["gpu_percent"] = found == gpu->by_pid.end() ? idle : found->second;
        } else {
            j["gpu_percent"] = nullptr;
        }
        j["parent"] = row.parent;
        j["depth"] = row.depth;
        j["signature"] = signature_name(row.signature.status);
        j["path"] = row.path.empty() ? row.signature.path : row.path;
        rows.push_back(std::move(j));
    }
    return json{{"processes", rows}, {"gpus", gpu ? json(gpu->adapters) : json(nullptr)}};
}

json live_activity_to_json(const LiveSample& sample, std::string_view state, std::string_view watch,
                           double seconds, std::int64_t sampled_at) {
    const bool measured = state == "ok" && seconds > 0;
    const auto rate = [measured, seconds](std::uint64_t bytes) -> json {
        return measured ? json(static_cast<double>(bytes) / seconds) : json(nullptr);
    };
    json rows = json::array();
    for (const auto& row : sample.rows) {
        rows.push_back({{"pid", row.id.pid}, {"started", row.id.started}, {"name", row.name},
                        {"sent_bytes_per_second", rate(row.counts.sent)},
                        {"received_bytes_per_second", rate(row.counts.received)},
                        {"disk_read_bytes_per_second", rate(row.counts.read)},
                        {"disk_write_bytes_per_second", rate(row.counts.written)},
                        {"gpu_percent", optional_value(row.gpu)}});
    }
    json writers = json::array();
    for (const auto& writer : sample.writers) {
        writers.push_back({{"pid", writer.id.pid}, {"started", writer.id.started},
                           {"name", writer.name}, {"writes", writer.writes}});
    }
    return {{"state", state}, {"sampled_at", sampled_at},
            {"seconds", measured ? json(seconds) : json(nullptr)}, {"partial", sample.partial},
            {"gpus", sample.gpus}, {"rows", std::move(rows)},
            {"file_watch", {{"state", watch}, {"partial", sample.watch_partial}, {"writers", std::move(writers)}}}};
}

json process_history_to_json(const std::vector<ProcessMinute>& minutes) {
    json out = json::array();
    for (const auto& m : minutes) {
        json leaders = json::array();
        for (const auto& p : m.leaders) {
            leaders.push_back(usage_json(p));
        }
        out.push_back({{"start", m.start}, {"leaders", leaders}});
    }
    return json{{"minutes", out}};
}

json to_json(const ServiceStatus& s) {
    return json{{"private_bytes", s.private_bytes}, {"cpu_percent", s.cpu_percent},
                {"handles", s.handles},             {"threads", s.threads},
                {"uptime_seconds", s.uptime_seconds}, {"clients", s.clients}};
}

}  // namespace pc::ipc
