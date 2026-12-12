// Console collector. Set resource limits before starting the self-check and readings.

#include "core/budget.h"
#include "core/exit_codes.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/self_check.h"
#include "core/stop_signal.h"
#include "platform/platform.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <new>
#include <string>
#include <string_view>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include "core/history_store.h"
#include "core/thread_pool.h"
#include "core/mft_scan.h"
#include "core/space_history.h"
#include "ipc/file_index_api.h"
#include "ipc/hub.h"
#include "ipc/hardware_payload.h"
#include "ipc/network_api.h"
#include "ipc/health_api.h"
#include "ipc/payloads.h"
#include "platform/pipe_server_win.h"
#include "platform/tray_win.h"
#include "platform/windows_process_source.h"
#include "platform/windows_source.h"
#include "platform/windows_change_journal.h"
#include "platform/windows_hardware.h"
#include "platform/windows_network.h"
#include "platform/windows_live_trace.h"
#include "platform/windows_health_probe.h"
#include "platform/sensor_helper_win.h"
#include "platform/windows_volume.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>
#include <windows.h>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#endif

namespace {

constexpr std::uint64_t mib = 1024ull * 1024ull;

// Hard limits enforced by Windows (Job Object). Starting values, see docs/BUDGET.md.
constexpr pc::platform::JobLimits job_limits{
    350 * mib,  // private memory: 150 MB for the app + 200 MB allowance for the C: file list
    20,         // % of the whole machine's CPU: room for heavy jobs later, but no runaway loop
    true,       // below-normal priority
};

constexpr auto self_check_interval = std::chrono::seconds(60);

// Memory the C: file list holds right now, for the self-check: its own allowance
// (Limits::max_file_index_bytes) is judged apart from the rest of the service. Whoever owns the
// list sets the source and clears it before the list goes away.
class FileListMemory {
public:
    void set(std::function<std::uint64_t()> source) {
        std::lock_guard lock(mutex_);
        source_ = std::move(source);
    }
    std::uint64_t operator()() const {
        std::lock_guard lock(mutex_);
        return source_ ? source_() : 0;
    }

private:
    mutable std::mutex mutex_;
    std::function<std::uint64_t()> source_;
};
FileListMemory file_list_memory;

// Clears file_list_memory when the owner's scope ends, however it ends.
struct ClearFileListMemory {
    ~ClearFileListMemory() { file_list_memory.set({}); }
};

#ifdef _WIN32

std::string format_value(std::optional<double> value, const char* units) {
    if (!value) {
        return "unavailable";
    }
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << *value << units;
    return text.str();
}

void print_system_info(const pc::SystemInfo& info) {
    constexpr double gib = 1024.0 * 1024 * 1024;
    std::printf("CPU %s (%u logical CPUs)\n", info.cpu.empty() ? "unavailable" : info.cpu.c_str(),
                info.logical_cpus);
    if (info.memory) {
        std::printf("Usable RAM %.2f GiB\n", static_cast<double>(info.memory->total) / gib);
    }
    std::printf("BIOS %s\n", info.bios.empty() ? "unavailable" : info.bios.c_str());
    const auto print_devices = [](const char* label, const std::vector<std::string>& names) {
        for (const auto& name : names) {
            std::printf("%s %s\n", label, name.c_str());
        }
    };
    print_devices("Graphics", info.graphics);
    print_devices("Display", info.displays);
    print_devices("Audio", info.audio);
}

void print_reading(const pc::Reading& reading) {
    std::optional<double> memory_percent;
    if (reading.memory) {
        memory_percent = 100.0 * static_cast<double>(reading.memory->used) /
                         static_cast<double>(reading.memory->total);
    }
    std::printf("CPU %s | Memory %s | Battery %s | Network down %s, up %s\n",
                format_value(reading.cpu_percent, "%").c_str(),
                format_value(memory_percent, "%").c_str(),
                format_value(reading.battery_percent, "%").c_str(),
                format_value(reading.receive_bytes_per_second, " B/s").c_str(),
                format_value(reading.send_bytes_per_second, " B/s").c_str());
    for (const auto& adapter : reading.adapters) {
        std::printf("  %s down %s, up %s\n", adapter.name.c_str(),
                    format_value(adapter.receive_bytes_per_second, " B/s").c_str(),
                    format_value(adapter.send_bytes_per_second, " B/s").c_str());
    }
    std::fflush(stdout);
}

const char* signature_label(pc::SignatureStatus status) {
    switch (status) {
    case pc::SignatureStatus::pending: return "checking signature";
    case pc::SignatureStatus::signed_file: return "signed";
    case pc::SignatureStatus::unsigned_file: return "no signature found";
    case pc::SignatureStatus::store_app: return "Store app";
    case pc::SignatureStatus::unavailable: return "signature unavailable";
    }
    return "signature unavailable";
}

std::string process_ram(const pc::ProcessUsage& process) {
    const auto memory = process.ram_bytes
        ? std::optional<double>{static_cast<double>(*process.ram_bytes) / static_cast<double>(mib)}
        : std::nullopt;
    return format_value(memory, " MiB");
}

void print_processes(const pc::ProcessPoll& processes) {
    if (processes.tree.empty()) {
        std::puts("Process list unavailable.");
        return;
    }
    std::printf("\nRunning processes (%zu)\n", processes.tree.size());
    for (const auto& row : processes.tree) {
        const auto indent = static_cast<int>(2 * std::min(row.depth, std::size_t{12}));
        std::printf("%*s%u %s | CPU %s | RAM %s | %s", indent, "", row.id.pid,
                    row.name.c_str(), format_value(row.cpu_percent, "%").c_str(),
                    process_ram(row).c_str(), signature_label(row.signature.status));
        if (!row.signature.path.empty()) {
            std::printf(" | %s", row.signature.path.c_str());
        }
        std::puts("");
    }
    std::fflush(stdout);
}

void print_process_history(const std::vector<pc::ProcessMinute>& recent) {
    for (const auto& minute : recent) {
        const auto time = static_cast<std::time_t>(minute.start);
        std::tm local{};
        char stamp[24]{};
        if (localtime_s(&local, &time) == 0) {
            std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", &local);
        }
        std::printf("\nSaved CPU and RAM leaders %s\n", stamp);
        for (const auto& row : minute.leaders) {
            std::printf("  %u %s | CPU %s | RAM %s\n", row.id.pid, row.name.c_str(),
                        format_value(row.cpu_percent, "%").c_str(), process_ram(row).c_str());
        }
    }
}

// Where the window's program is: next to the service once installed (batch 10), or in the
// Flutter build folder while developing (build/<preset>/ -> ../../ui/build/...).
std::wstring find_window_exe() {
    namespace fs = std::filesystem;
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n == MAX_PATH) {
        return {};
    }
    const fs::path dir = fs::path(buf).parent_path();
    for (const fs::path& candidate :
         {dir / "window" / "panopticontrol_window.exe",
          dir / ".." / ".." / "ui" / "build" / "windows" / "x64" / "runner" / "Release" / "panopticontrol_window.exe"}) {
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) {
            return fs::weakly_canonical(candidate, ec).wstring();
        }
    }
    return {};
}

struct Options {
    bool show_processes = false;
    bool tray = true;
    bool index_once = false;  // --index: build the C: file list once, print timings, exit
    std::string live_check;   // --live-check <folder>: build, then follow changes made in <folder>, exit
};

// How much memory the file list may take: its own allowance (Limits::max_file_index_bytes),
// separate from the rest of the service's 135 MB.
std::uint64_t index_headroom() {
    return pc::Limits{}.max_file_index_bytes;
}

// One-shot benchmark for docs/BUDGET.md: scan C:, then time some searches.
void index_once(pc::RotatingLog& log) {
    using namespace pc;
    using Clock = std::chrono::steady_clock;
    platform::WindowsVolume volume('C');
    ScanOptions options;
    options.max_index_bytes = index_headroom();
    std::printf("Reading the C: file table (read-only)...\n");
    ClearFileListMemory clear_on_exit;
    file_list_memory.set([allowance = options.max_index_bytes] { return allowance; });
    const auto before = platform::sample_own_process().private_bytes;
    int shown = -1;
    auto out = scan_mft(volume, options, {}, [&shown](const ScanProgress& p) {
        // One line per 10% (pass 1 counts, pass 2 builds), so a saved log stays short.
        const int tenth = p.records_total == 0 ? 0 : static_cast<int>(10 * p.records_done / p.records_total);
        if (tenth != shown) {
            shown = tenth;
            std::printf("  %d%%\n", tenth * 10);
        }
    });
    const auto& counted = out.stats.counted;
    std::printf("Counted: %llu record slots, %llu names (%.1f MB of names), %llu folders; build needs up to %.1f MB, allowed %.1f MB\n",
                static_cast<unsigned long long>(counted.slots), static_cast<unsigned long long>(counted.names),
                counted.name_bytes / 1048576.0, static_cast<unsigned long long>(counted.folders),
                out.stats.peak_estimate / 1048576.0, options.max_index_bytes / 1048576.0);
    if (out.index) file_list_memory.set([bytes = out.index->memory_bytes()] { return std::uint64_t{bytes}; });
    if (!out.index) {
        std::printf("Failed: %s\n", out.error.c_str());
        log.warn("index: " + out.error);
        return;
    }
    const auto& ix = *out.index;
    const auto& st = out.stats;
    const auto after = platform::sample_own_process().private_bytes;
    std::printf("Records: %llu slots, %llu in use, %llu damaged, %llu extension; MFT in %llu pieces, %.1f MB read\n",
                static_cast<unsigned long long>(st.records_total), static_cast<unsigned long long>(st.records_in_use),
                static_cast<unsigned long long>(st.damaged), static_cast<unsigned long long>(st.extension_records),
                static_cast<unsigned long long>(st.extents), st.bytes_read / 1048576.0);
    std::printf("Time: read %.2f s, parse and build %.2f s\n", st.read_seconds, st.parse_seconds);
    std::printf("Index: %llu files, %llu folders, %.1f MB (%.1f bytes per file); service private memory %.1f -> %.1f MB\n",
                static_cast<unsigned long long>(ix.file_count()), static_cast<unsigned long long>(ix.dir_count()),
                ix.memory_bytes() / 1048576.0, static_cast<double>(ix.memory_bytes()) / std::max<std::uint64_t>(1, ix.entry_count()),
                before / 1048576.0, after / 1048576.0);
    const auto root = ix.dir_info(ix.root());
    std::printf("C: total: %.2f GB, %.2f GB on disk\n", root.size / 1073741824.0, root.allocated / 1073741824.0);
    std::vector<double> times;
    for (auto text : {"report", "setup", "microsoft", "zzzzqq", "node_modules", ".dll", "photo", "a", "windows",
                      "cache", "driver", "update", "backup", "music", "video", "program", "dat", "index", "system", "x"}) {
        SearchQuery q;
        q.text = text;
        const auto t0 = Clock::now();
        (void)ix.search(q);
        times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    }
    std::sort(times.begin(), times.end());
    std::printf("Search (20 queries): median %.1f ms, slowest %.1f ms\n", times[times.size() / 2], times.back());
    std::printf("Biggest files:\n");
    for (auto id : ix.biggest_files(ix.root(), 5)) {
        std::printf("  %8.2f GB  %s\n", ix.info(id).allocated / 1073741824.0, ix.path(id).c_str());
    }
    std::printf("Top-level folders:\n");
    for (auto id : ix.children(ix.root(), 8)) {
        std::printf("  %8.2f GB  %s\n", ix.info(id).allocated / 1073741824.0, ix.path(id).c_str());
    }
    log.info("index: " + std::to_string(ix.file_count()) + " files, " + std::to_string(ix.memory_bytes() / 1048576) + " MB");
}

// Batch 4 check (admin, console): build the C: list, then make, grow, rename and delete one test
// file inside `folder` and time how long each change takes to show up through the change journal.
// Writes only the test file (deleted at the end) and a scratch history in the app's temp folder.
void live_check(const pc::DataDir& data, const std::string& folder, pc::RotatingLog& log) {
    using namespace pc;
    using Clock = std::chrono::steady_clock;
    using json = nlohmann::json;
    namespace fs = std::filesystem;
    const fs::path dir = fs::absolute(fs::path(folder));
    fs::create_directories(dir);
    std::error_code ec;
    fs::remove(data.root() / "temp" / "live-check-space.sqlite3", ec);
    SpaceHistory history(data.root() / "temp" / "live-check-space.sqlite3");
    ThreadPool pool(2, 4);
    ClearFileListMemory clear_on_exit;
    ipc::FileIndexApi::Options o;
    o.memory_headroom = index_headroom;
    o.elevated = true;
    o.journal = [] { return std::make_unique<platform::WindowsChangeJournal>('C'); };
    o.history = &history;
    {
        const auto own = data.root().u8string();
        o.excluded_path.assign(own.begin(), own.end());
    }
    ipc::FileIndexApi api(pool, [] { return std::make_unique<platform::WindowsVolume>('C'); }, o, [](const json&) {});
    file_list_memory.set([&api] { return api.held_bytes(); });
    std::printf("Building the C: file list (read-only)...\n");
    api.handle("index_start", nullptr);
    for (int i = 0; i < 1200 && api.status()["state"] == "scanning"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto st = api.status();
    if (st["state"] != "ready") {
        std::printf("Not ready: %s\n", st.dump().c_str());
        return;
    }
    std::printf("Ready: %s files, %.1f s. Live: %s\n", st["files"].dump().c_str(), st["seconds"].get<double>(),
                st["live"].dump().c_str());

    const auto u8 = [](const fs::path& p) { const auto s = p.u8string(); return std::string(s.begin(), s.end()); };
    auto wait_for = [&](const char* what, auto&& seen) {
        const auto t0 = Clock::now();
        for (int i = 0; i < 300; ++i) {
            try {
                if (seen()) {
                    std::printf("  %-28s seen after %6.0f ms\n", what,
                                std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
                    return true;
                }
            } catch (const std::exception&) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        std::printf("  %-28s NOT seen within 15 s\n", what);
        return false;
    };
    auto find = [&](const std::string& name) {
        return api.handle("search", {{"text", name}, {"inside", u8(dir)}, {"kind", "files"}});
    };
    auto write_mb = [](const fs::path& p, int mb, bool append) {
        std::ofstream f(p, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
        const std::vector<char> block(1 << 20, 'x');
        for (int i = 0; i < mb; ++i) f.write(block.data(), static_cast<std::streamsize>(block.size()));
    };
    const auto a = dir / "panopticontrol-live-check.bin";
    const auto b = dir / "panopticontrol-live-check-renamed.bin";
    fs::remove(a, ec);
    fs::remove(b, ec);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::printf("Changes in %s:\n", u8(dir).c_str());
    write_mb(a, 64, false);
    wait_for("new 64 MB file", [&] { return find("live-check.bin")["total"] == 1; });
    if (const auto r = find("live-check.bin"); r["total"] == 1) {
        std::printf("    seen as: size %s, on disk %s\n", r["items"][0]["size"].dump().c_str(),
                    r["items"][0]["allocated"].dump().c_str());
    }
    write_mb(a, 64, true);
    wait_for("grown to 128 MB", [&] {
        const auto r = find("live-check.bin");
        return r["total"] == 1 && r["items"][0]["size"].get<std::uint64_t>() == (128ull << 20);
    });
    fs::rename(a, b);
    wait_for("renamed", [&] { return find("live-check-renamed")["total"] == 1 && find("live-check.bin")["total"] == 0; });
    fs::remove(b);
    wait_for("deleted", [&] { return find("live-check")["total"] == 0; });
    std::printf("Recorded big changes (live status %s):\n", api.status()["live"].dump().c_str());
    // Keep the reply alive: in a range-for, a member of a temporary would dangle (before C++23).
    const auto recorded = api.handle("space_new_files", json::object());
    for (const auto& e : recorded["items"]) {
        std::printf("  %-8s %8.1f MB  %s\n", e["kind"].get<std::string>().c_str(), e["delta"].get<double>() / 1048576.0,
                    e["path"].get<std::string>().c_str());
    }

    std::printf("Idle for 30 s with live updates on...\n");
    const auto s0 = platform::sample_own_process();
    const auto t0 = Clock::now();
    std::this_thread::sleep_for(std::chrono::seconds(30));
    const auto s1 = platform::sample_own_process();
    const double wall = std::chrono::duration<double>(Clock::now() - t0).count();
    const double cpu = (s1.cpu_time_100ns - s0.cpu_time_100ns) / 1e7 / wall / platform::logical_cpu_count() * 100.0;
    st = api.status();
    std::printf("Idle: %.3f%% CPU (whole machine), private memory %.1f MB, %u threads, %u handles\n", cpu,
                s1.private_bytes / 1048576.0, s1.threads, s1.handles);
    std::printf("Live: %s\n", st["live"].dump().c_str());
    log.info("live check: " + st["live"].dump());
    api.cancel_and_wait();
}

nlohmann::json health_live_reading(const pc::Reading& reading, const pc::ProcessPoll& processes,
                                  bool want_security, bool want_slowdown) {
    using nlohmann::json;
    json sample{{"cpu_percent", reading.cpu_percent ? json(*reading.cpu_percent) : json(nullptr)},
                {"memory_used_percent", nullptr}};
    if (reading.memory && reading.memory->total > 0) {
        sample["memory_used_percent"] = 100.0 * static_cast<double>(reading.memory->used) /
                                        static_cast<double>(reading.memory->total);
    }
    if (want_security) {
        auto rows = json::array();
        int checked = 0;
        for (const auto& process : processes.tree) {
            switch (process.signature.status) {
            case pc::SignatureStatus::unsigned_file:
                if (rows.size() < 25) {
                    rows.push_back({{"pid", process.id.pid}, {"name", process.name}, {"path", process.path}});
                }
                [[fallthrough]];
            case pc::SignatureStatus::signed_file:
            case pc::SignatureStatus::store_app:
                ++checked;
                break;
            default:
                break;
            }
        }
        sample["unsigned_processes"] = std::move(rows);
        sample["checked_signatures"] = checked;
    }
    if (want_slowdown) {
        std::vector<const pc::ProcessRow*> rows;
        rows.reserve(processes.tree.size());
        for (const auto& process : processes.tree) {
            rows.push_back(&process);
        }
        const auto length = std::min<std::size_t>(rows.size(), 8);
        const auto middle = rows.begin() + static_cast<std::ptrdiff_t>(length);
        const auto leaders = [&](bool by_cpu) {
            const auto score = [by_cpu](const pc::ProcessRow* p) {
                return by_cpu ? p->cpu_percent.value_or(0) : static_cast<double>(p->ram_bytes.value_or(0));
            };
            std::partial_sort(rows.begin(), middle, rows.end(),
                              [&](const auto* a, const auto* b) { return score(a) > score(b); });
            auto list = json::array();
            for (auto i = rows.begin(); i != middle; ++i) {
                const auto& p = **i;
                if (score(&p) > 0) {
                    list.push_back({{"pid", p.id.pid}, {"name", p.name},
                                    {"cpu_percent", p.cpu_percent ? json(*p.cpu_percent) : json(nullptr)},
                                    {"ram_bytes", p.ram_bytes ? json(*p.ram_bytes) : json(nullptr)}});
                }
            }
            return list;
        };
        sample["cpu_leaders"] = leaders(true);
        sample["memory_leaders"] = leaders(false);
    }
    return sample;
}

void collect_readings(const pc::DataDir& data, pc::StopSignal& stop, pc::RotatingLog& log,
                      const Options& options) {
    const bool show_processes = options.show_processes;
    using namespace pc;
    using namespace std::chrono_literals;
    WindowsSource source;
    ReadingLoop readings(source);
    WindowsHardware hardware;
    BatteryHistorySampler battery_history;
    SensorHistorySampler sensor_history;
    std::optional<std::int64_t> last_sensor_sample, last_nvme_sample;
    std::mutex hardware_mutex;
    HardwareSnapshot latest_hardware;
    std::optional<nlohmann::json> latest_sensors;
    platform::SensorHelper sensor_helper;
    std::atomic<bool> refresh_requested{false};
    WindowsProcessSource process_source;
    ProcessMonitor processes(process_source);
    platform::WindowsLiveTrace live_trace;
    const std::string live_topic = "live.activity";
    std::unique_ptr<HistoryStore> history;
    std::mutex history_mutex;  // the pipe thread reads history while the worker writes it
    const auto history_unavailable = [&](const std::runtime_error& error) {
        log.warn(std::string("history unavailable: ") + error.what());
        std::fprintf(stderr, "History unavailable: %s\n", error.what());
    };
    try {
        history = std::make_unique<HistoryStore>(data.root() / "history.sqlite3");
        if (show_processes) {
            print_process_history(history->recent_process_minutes());
        }
    } catch (const std::runtime_error& error) {
        history_unavailable(error);
        history.reset();
    }

    const auto save = [&](const std::optional<MinuteBucket>& bucket,
                          const std::optional<ProcessMinute>& process_minute,
                          const std::optional<MinuteBucket>& battery_minute,
                          const std::optional<SensorMinute>& sensor_minute) {
        std::lock_guard lock(history_mutex);
        if (!history || (!bucket && !process_minute && !battery_minute && !sensor_minute)) {
            return;
        }
        try {
            if (bucket) {
                history->append(*bucket);
            }
            if (battery_minute) {
                history->append(*battery_minute);
            }
            if (sensor_minute) {
                history->append_sensors(*sensor_minute);
            }
            if (process_minute) {
                history->append_processes(*process_minute);
            }
            const auto now = std::chrono::floor<std::chrono::seconds>(
                std::chrono::system_clock::now()).time_since_epoch().count();
            history->maintain(now);
        } catch (const std::runtime_error& error) {
            history_unavailable(error);
            history.reset();
        }
    };

    struct SignatureCheck {
        ProcessId id;
        std::future<ProcessSignature> result;
    };
    std::optional<SignatureCheck> checking;
    const SystemInfo system_info = source.system_info();
    print_system_info(system_info);
    const nlohmann::json system_info_json = ipc::to_json(system_info);

    // --- The window's connection (batch 5) -------------------------------------------------
    const auto started = std::chrono::steady_clock::now();
    std::mutex status_mutex;
    ipc::ServiceStatus status;  // refreshed by the worker every 5 s
    platform::ProcessSample last_sample = platform::sample_own_process();
    auto last_sample_at = started;

    // Workers for readings, signature checks and file-list scans.
    ThreadPool pool(4, 8);
    ipc::NetworkApi network(pool, history, history_mutex, {
        [] { return platform::network_connections(nlohmann::json::object()); },
        platform::network_configuration,
        [&data](std::string_view kind, const nlohmann::json& params, std::stop_token token,
                const ipc::NetworkApi::Report& report) {
            if (kind == "ping") return platform::network_ping(params, token, report);
            if (kind == "discovery") return platform::network_discover(params.at("adapter").get<std::string>(), token);
            if (kind == "wifi") return platform::network_wifi(params.at("scan").get<bool>(), token);
            if (kind == "speed") return platform::network_ndt7(token, report);
            return platform::network_srum(data, token);
        }
    });

    // The Search and Space pages (batch 3): the C: file list, built on request.
    ipc::Hub* hub_for_index = nullptr;
    std::mutex hub_for_index_mutex;
    // Space over time (batch 4): its own capped database, next to the readings history.
    std::unique_ptr<SpaceHistory> space_history;
    try {
        space_history = std::make_unique<SpaceHistory>(data.root() / "space.sqlite3");
    } catch (const std::exception& error) {
        log.warn(std::string("space history unavailable: ") + error.what());
    }
    ipc::FileIndexApi::Options index_options;
    index_options.memory_headroom = index_headroom;
    index_options.elevated = platform::process_is_elevated();
    index_options.journal = [] { return std::make_unique<platform::WindowsChangeJournal>('C'); };
    index_options.history = space_history.get();
    {
        // Changes to the app's own files (logs, databases) must not show up as disk growth.
        const auto own = data.root().u8string();
        index_options.excluded_path.assign(own.begin(), own.end());
    }
    ipc::FileIndexApi index_api(
        pool, [] { return std::make_unique<platform::WindowsVolume>('C'); }, index_options,
        [&](const nlohmann::json& st) {
            std::lock_guard lock(hub_for_index_mutex);
            if (hub_for_index && hub_for_index->has_subscribers(ipc::FileIndexApi::topic)) {
                hub_for_index->publish(ipc::FileIndexApi::topic, st);
            }
        });
    file_list_memory.set([&index_api] { return index_api.held_bytes(); });
    ClearFileListMemory clear_file_list_memory;  // destroyed before index_api
    std::mutex health_live_mutex;
    auto health_live = nlohmann::json::object();
    ipc::HealthApi health_api(
        pool, stop, history, history_mutex, space_history.get(),
        [&stop](std::string_view name, const HealthSourceState& previous, std::int64_t now) {
            return platform::collect_windows_health(name, previous, now, stop);
        },
        [] {
            return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()).time_since_epoch().count();
        },
        [&] {
            std::lock_guard lock(health_live_mutex);
            auto sample = health_live;
            sample["uptime_seconds"] = GetTickCount64() / 1000;
            return sample;
        },
        [&log](const std::string& line) { log.warn(line); });
    std::vector<std::string> methods{"system_info", "process_history", "status", "refresh", "hardware",
                                     "battery_history", "sensor_history", "live.watch_file", "live.cancel_file_watch"};
    methods.insert(methods.end(), ipc::FileIndexApi::methods().begin(), ipc::FileIndexApi::methods().end());
    methods.insert(methods.end(), ipc::NetworkApi::methods().begin(), ipc::NetworkApi::methods().end());
    methods.insert(methods.end(), ipc::HealthApi::methods().begin(), ipc::HealthApi::methods().end());

    ipc::Hub hub(
        {"readings", "processes", "status", "hardware", ipc::FileIndexApi::topic, ipc::NetworkApi::topic,
         ipc::NetworkApi::connections_topic, ipc::NetworkApi::diagnostic_topic, live_topic}, methods,
        [&](const std::string& method, const nlohmann::json& params) -> nlohmann::json {
            if (index_api.handles(method)) {
                return index_api.handle(method, params);
            }
            if (method.starts_with("network.")) {
                auto result = network.handle(method, params);
                stop.wake();
                return result;
            }
            if (method == "live.watch_file") {
                if (stop.requested() || !hub.has_subscribers(live_topic)) {
                    return {{"state", "inactive"}};
                }
                if (!params.is_object() || params.size() != 1 || !params.contains("path") ||
                    !params.at("path").is_string()) {
                    throw ipc::RequestError{"invalid_argument", "Supply one local file path"};
                }
                const auto watch = live_trace.watch(params.at("path").get_ref<const std::string&>());
                nlohmann::json result{{"state", watch.state}};
                if (watch.win32_error) result["win32_error"] = *watch.win32_error;
                return result;
            }
            if (method == "live.cancel_file_watch") {
                live_trace.cancel_watch();
                return {{"state", "cancelled"}};
            }
            if (health_api.handles(method)) {
                return health_api.handle(method, params);
            }
            if (method == "refresh") {
                // The window's refresh button: take readings now instead of at the next 5 s tick.
                refresh_requested = true;
                stop.wake();
                return nlohmann::json::object();
            }
            if (method == "system_info") {
                return system_info_json;
            }
            if (method == "hardware") {
                std::lock_guard lock(hardware_mutex);
                return ipc::hardware_to_json(latest_hardware, latest_sensors);
            }
            if (method == "battery_history") {
                std::lock_guard lock(history_mutex);
                if (!history) {
                    throw ipc::RequestError{"unavailable", "history is unavailable"};
                }
                return ipc::battery_history_to_json(*history, params);
            }
            if (method == "sensor_history") {
                const auto now = std::chrono::floor<std::chrono::seconds>(
                    std::chrono::system_clock::now()).time_since_epoch().count();
                std::lock_guard lock(history_mutex);
                if (!history) {
                    throw ipc::RequestError{"unavailable", "history is unavailable"};
                }
                return ipc::sensor_history_to_json(*history, params, now);
            }
            if (method == "process_history") {
                std::lock_guard lock(history_mutex);
                if (!history) {
                    throw ipc::RequestError{"unavailable", "history is unavailable"};
                }
                return ipc::process_history_to_json(history->recent_process_minutes());
            }
            std::lock_guard lock(status_mutex);
            return ipc::to_json(status);
        });
    {
        std::lock_guard lock(hub_for_index_mutex);
        hub_for_index = &hub;
    }
    // As administrator, build the C: list at start so space history and live updates run on
    // their own (batch 4). Without admin the window shows how to start it.
    if (index_options.elevated) {
        try {
            index_api.handle("index_start", nullptr);
            log.info("file list: building C: at start");
        } catch (const std::exception& error) {
            log.warn(std::string("file list not started: ") + error.what());
        }
    }
    platform::PipeServer pipe(hub, {}, [&log](const std::string& line) { log.warn(line); });
    if (std::string error; !pipe.start(error)) {
        // The collector still works without the pipe; the window just can't connect.
        log.error("pipe not started: " + error);
        std::fprintf(stderr, "Window connection unavailable: %s\n", error.c_str());
    } else {
        log.info("pipe ready");
    }

    std::optional<platform::TrayIcon> tray;
    if (options.tray) {
        tray.emplace(
            platform::TrayIcon::Actions{
                [&log] {
                    if (platform::process_is_elevated()) {
                        // A window started from here would run as administrator too; it mustn't.
                        log.warn("tray: not opening the window from an elevated service; start it yourself");
                        return;
                    }
                    const auto exe = find_window_exe();
                    if (exe.empty() || !platform::launch_program(exe)) {
                        log.warn("tray: the window program was not found or did not start");
                    }
                },
                [&stop] { stop.request(exit_code::ok); }},
            [&log](const std::string& line) { log.warn(line); });
        tray->start();
    }

    const auto refresh_status = [&] {
        const auto now = std::chrono::steady_clock::now();
        const auto sample = platform::sample_own_process();
        const double wall_100ns =
            std::chrono::duration<double>(now - last_sample_at).count() * 1e7 * platform::logical_cpu_count();
        std::lock_guard lock(status_mutex);
        status.private_bytes = sample.private_bytes;
        status.handles = sample.handles;
        status.threads = sample.threads;
        status.cpu_percent = wall_100ns > 0
            ? 100.0 * static_cast<double>(sample.cpu_time_100ns - last_sample.cpu_time_100ns) / wall_100ns
            : 0.0;
        status.uptime_seconds = std::chrono::duration_cast<std::chrono::seconds>(now - started).count();
        status.clients = static_cast<std::uint32_t>(hub.client_count());
        last_sample = sample;
        last_sample_at = now;
        return ipc::to_json(status);
    };

    const auto publish_live = [&](std::span<const ProcessRow> rows, const ProcessGpuUse* gpu) {
        const auto sample = live_trace.sample(rows, gpu);
        const auto wall = std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now()).time_since_epoch().count();
        hub.publish(live_topic, ipc::live_activity_to_json(sample.activity, sample.state, sample.watch,
                                                         sample.seconds, wall));
    };

    std::optional<std::future<void>> pending;
    auto next_hardware = std::chrono::steady_clock::time_point{};
    auto next_core_readings = std::chrono::steady_clock::time_point{};
    auto last_poll = std::chrono::steady_clock::now() - 1h;
    while (!stop.requested()) {
        // A refresh may wake the loop early, but readings are never taken more than once a second.
        const auto since = std::chrono::steady_clock::now() - last_poll;
        if (since < 1s && stop.wait_for(1s - since)) {
            break;
        }
        live_trace.demand(hub.has_subscribers(live_topic));
        if (pending && pending->wait_for(0s) == std::future_status::ready) {
            pending->get();
            pending.reset();
        }
        if (!pending) {
            last_poll = std::chrono::steady_clock::now();
            pending = pool.try_submit([&] {
                const auto now = std::chrono::steady_clock::now();
                std::optional<MinuteBucket> battery_minute;
                std::optional<HardwareSnapshot> battery_sample;
                if (now >= next_hardware) {
                    next_hardware = now + 5s;
                    battery_sample = hardware.sample();
                    battery_minute = battery_history.add(*battery_sample->sampled_at, battery_sample->battery);
                }
                const auto& sensors = sensor_helper.poll();

                // Temperature history: each helper sample and each NVMe read is counted once.
                std::vector<SensorSample> sensor_values;
                if (sensors) {
                    const auto at = sensors->at("sampled_at").get<std::int64_t>();
                    if (at != last_sensor_sample) {
                        last_sensor_sample = at;
                        sensor_values = ipc::sensor_samples(*sensors);
                    }
                }
                if (battery_sample && battery_sample->nvme_drives &&
                    battery_sample->drives_sampled_at != last_nvme_sample) {
                    last_nvme_sample = battery_sample->drives_sampled_at;
                    const auto drives = ipc::nvme_samples(*battery_sample->nvme_drives);
                    sensor_values.insert(sensor_values.end(), drives.begin(), drives.end());
                }
                std::optional<SensorMinute> sensor_minute;
                if (!sensor_values.empty()) {
                    const auto wall = std::chrono::floor<std::chrono::seconds>(
                        std::chrono::system_clock::now()).time_since_epoch().count();
                    sensor_minute = sensor_history.add(wall, sensor_values);
                }
                {
                    std::lock_guard lock(hardware_mutex);
                    if (battery_sample) latest_hardware = std::move(*battery_sample);
                    latest_sensors = sensors;
                    if (hub.has_subscribers("hardware")) {
                        hub.publish("hardware", ipc::hardware_to_json(latest_hardware, latest_sensors));
                    }
                }

                const bool refresh = refresh_requested.exchange(false);
                const bool core_due = now >= next_core_readings || refresh;
                const bool network_wanted = hub.has_subscribers(ipc::NetworkApi::topic);
                const bool connections_wanted = hub.has_subscribers(ipc::NetworkApi::connections_topic);
                std::vector<AdapterCounters> adapters;
                if (core_due || network_wanted) {
                    adapters = WindowsSource::sample_adapters();
                    const auto wall = std::chrono::floor<std::chrono::seconds>(
                        std::chrono::system_clock::now()).time_since_epoch().count();
                    network.sample(adapters, now, wall, connections_wanted);
                    if (network_wanted) hub.publish(ipc::NetworkApi::topic, network.rates());
                }
                if (connections_wanted && core_due)
                    hub.publish(ipc::NetworkApi::connections_topic, network.connections());
                if (hub.has_subscribers(ipc::NetworkApi::diagnostic_topic)) {
                    if (auto diagnostic = network.updated_diagnostic())
                        hub.publish(ipc::NetworkApi::diagnostic_topic, *diagnostic);
                }
                const bool live_wanted = hub.has_subscribers(live_topic);
                if (!core_due) {
                    if (live_wanted) {
                        const auto raw = source.sample(std::move(adapters));
                        std::vector<ProcessRow> identities;
                        if (auto list = process_source.snapshot()) {
                            identities.reserve(list->items.size());
                            for (auto& input : list->items) {
                                ProcessRow row;
                                row.id = {input.pid, input.started.value_or(0)};
                                row.name = std::move(input.name);
                                identities.push_back(std::move(row));
                            }
                        }
                        publish_live(identities, raw.process_gpus ? &*raw.process_gpus : nullptr);
                    }
                    save({}, {}, battery_minute, sensor_minute);
                    return;
                }
                next_core_readings = now + 5s;
                const auto result = readings.poll(source.sample(std::move(adapters)));
                if (checking && checking->result.wait_for(0s) == std::future_status::ready) {
                    processes.accept_signature(checking->id, checking->result.get());
                    checking.reset();
                }
                const auto process_result = processes.poll();
                if (live_wanted) {
                    const auto& gpu = result.current.process_gpus;
                    publish_live(process_result.tree, gpu ? &*gpu : nullptr);
                }
                const bool health_security = health_api.security_active();
                {
                    auto sample = health_live_reading(result.current, process_result, health_security,
                                                      health_api.slowdown_active());
                    std::lock_guard lock(health_live_mutex);
                    health_live = std::move(sample);
                }
                print_reading(result.current);
                // Publish only what someone on the pipe asked for; with the window closed this
                // builds no JSON at all.
                if (hub.has_subscribers("readings")) {
                    hub.publish("readings", ipc::to_json(result.current));
                }
                const bool processes_wanted = hub.has_subscribers("processes");
                if (processes_wanted) {
                    const auto& gpu = result.current.process_gpus;
                    hub.publish("processes", ipc::processes_to_json(process_result, gpu ? &*gpu : nullptr));
                }
                {
                    auto status_json = refresh_status();
                    if (hub.has_subscribers("status")) {
                        hub.publish("status", status_json);
                    }
                }
                if (show_processes) {
                    print_processes(process_result);
                }
                if (show_processes || processes_wanted || health_security) {
                    if (!checking) {
                        if (const auto id = processes.next_signature()) {
                            auto task = std::make_shared<std::packaged_task<ProcessSignature()>>(
                                [&process_source, id = *id] { return process_source.signature(id); });
                            auto checked = task->get_future();
                            if (pool.try_submit([task] { (*task)(); })) {
                                checking.emplace(SignatureCheck{*id, std::move(checked)});
                            }
                        }
                    }
                }

                save(result.completed, process_result.completed, battery_minute, sensor_minute);
            });
        }
        health_api.tick();
        const bool fast_poll = hub.has_subscribers("hardware") || hub.has_subscribers(ipc::NetworkApi::topic) ||
                               hub.has_subscribers(ipc::NetworkApi::diagnostic_topic) || hub.has_subscribers(live_topic);
        stop.wait_for(fast_poll ? 1s : 5s);
    }
    file_list_memory.set({});     // before index_api goes away
    index_api.cancel_and_wait();  // a scan in progress stops at its next read
    {
        std::lock_guard lock(hub_for_index_mutex);
        hub_for_index = nullptr;
    }
    live_trace.demand(false);
    network.stop();
    pool.close();
    if (pending) {
        pending->get();
    }
    // The worker has stopped publishing; now close the window connection and the tray.
    if (tray) {
        tray->stop();
    }
    pipe.stop();
    network.flush();
    save(readings.flush(), processes.flush(), battery_history.flush(), sensor_history.flush());
}

#endif

}  // namespace

int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[]) {
    using namespace pc;

#ifdef _WIN32
    if (argc > 1 && std::string_view(argv[1]) == "--internal-health-probe") {
        return argc == 4 ? platform::run_windows_health_probe(argv[2], argv[3]) : 1;
    }
#endif

    // 1. Only one copy. Checked before anything else, so a second copy touches nothing.
    auto instance_lock = platform::SingleInstanceLock::try_acquire("Panopticontrol.SingleInstance");
    if (!instance_lock) {
        std::fputs("Panopticontrol is already running.\n", stderr);
        return exit_code::already_running;
    }

    // 2. Resource limits, as early as possible so everything after this is covered.
    const platform::JobReport job = platform::apply_job_limits(job_limits);

    // 3. Ctrl+C / window close -> clean stop. Installed before any thread starts.
    StopSignal stop;
    StopSignal cleanup_done;
    platform::install_stop_handler([&] { stop.request(exit_code::ok); },
                                   [&] { cleanup_done.wait_for(std::chrono::seconds(4)); });

    int code = exit_code::ok;
    try {
        const DataDir data(default_data_dir());
        data.prepare();
        RotatingLog log(LogConfig{data.logs()});
        log.info("starting");

        if (!job.errors.empty()) {
            log.warn("resource limits: " + job.errors);
        }
#ifdef _WIN32
        if (!job.assigned || !job.memory_capped) {
            log.error("could not apply the memory limit; refusing to run without it");
            std::fputs("Could not apply resource limits. See the log.\n", stderr);
            cleanup_done.request(0);
            return exit_code::limits_failed;
        }
        log.info(std::string("limits on: memory 350 MB (150 + 200 for the file list), cpu ") +
                 (job.cpu_capped ? "20%" : "not capped") + ", below-normal priority");
#endif

        SelfCheck self_check(
            make_process_sampler(data, [] { return file_list_memory(); }), BudgetJudge{}, self_check_interval,
            [&](const Verdict&) { stop.request(exit_code::over_budget); }, log);
        self_check.start();

        log.info("running");
        std::printf("Panopticontrol is running (data folder: %s). Press Ctrl+C to stop.\n",
                    data.root().string().c_str());

#ifdef _WIN32
        Options options;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--processes") {
                options.show_processes = true;
            } else if (arg == "--no-tray") {
                options.tray = false;
            } else if (arg == "--index") {
                options.index_once = true;
            } else if (arg == "--live-check" && i + 1 < argc) {
                options.live_check = argv[++i];
            }
        }
        if (!options.live_check.empty()) {
            live_check(data, options.live_check, log);
            stop.request(exit_code::ok);
        } else if (options.index_once) {
            index_once(log);
            stop.request(exit_code::ok);
        } else {
            collect_readings(data, stop, log, options);
        }
#endif
        code = stop.wait();
        self_check.stop();
        log.info("stopped with exit code " + std::to_string(code));
    } catch (const std::bad_alloc&) {
        // Windows refused memory: we hit the Job Object's hard cap.
        std::fputs("Stopped: over the memory limit.\n", stderr);
        code = exit_code::over_budget;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Error: %s\n", e.what());
        code = exit_code::error;
    }
    cleanup_done.request(0);
    return code;
}
