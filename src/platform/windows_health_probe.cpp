#include "platform/windows_health_probe.h"

#include "platform/unique_handle.h"
#include "platform/windows_diagnostics.h"
#include "platform/windows_events.h"
#include "platform/windows_inventory.h"
#include "platform/windows_update.h"

#include <objbase.h>
#include <roapi.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace pc::platform {
namespace {

using nlohmann::json;
using namespace std::chrono_literals;

constexpr DWORD output_limit = 2 * 1024 * 1024;
constexpr auto probe_timeout = 25s;

struct ViewCloser {
    void operator()(void* address) const { UnmapViewOfFile(address); }
};

using MappingView = std::unique_ptr<void, ViewCloser>;

struct AttributeCloser {
    void operator()(LPPROC_THREAD_ATTRIBUTE_LIST list) const { DeleteProcThreadAttributeList(list); }
};

std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

HealthBatch failed(std::string_view source, std::int64_t now, const char* state = "unavailable") {
    return {std::string(source), state, now, std::nullopt, std::nullopt, {}};
}

bool is_slow_probe(std::string_view source) {
    return source == "security" || source == "diagnostics" || source == "slowdown" ||
           source == "inventory" || source == "wer_crashes" || source == "windows_update_history" ||
           source == "pending_windows_updates";
}

HealthBatch collect_in_child(std::string_view source, std::int64_t now) {
    if (source == "security") {
        return read_windows_security(now);
    }
    if (source == "diagnostics") {
        return read_windows_diagnostics(now);
    }
    if (source == "slowdown") {
        return read_slowdown_sample(now);
    }
    if (source == "inventory") {
        return read_windows_inventory(now);
    }
    if (source == "wer_crashes") {
        return read_wer_reports(now);
    }
    if (source == "windows_update_history" || source == "pending_windows_updates") {
        return collect_windows_update(source, now);
    }
    return failed(source, now, "unsupported");
}

json encode(const HealthBatch& batch) {
    auto events = json::array();
    for (const auto& e : batch.events) {
        events.push_back({{"time", e.time}, {"key", e.key}, {"kind", e.kind}, {"provider", e.provider},
                          {"code", e.code ? json(*e.code) : json(nullptr)}, {"title", e.title},
                          {"detail", e.detail}, {"facts", e.facts}});
    }
    return {{"state", batch.state}, {"cursor", batch.cursor ? json(*batch.cursor) : json(nullptr)},
            {"data", batch.data ? *batch.data : json(nullptr)}, {"events", std::move(events)}};
}

HealthBatch decode(const json& reply, std::string_view source, std::int64_t now) {
    HealthBatch batch{std::string(source), reply.at("state").get<std::string>(), now, std::nullopt,
                      std::nullopt, {}};
    if (!reply.at("cursor").is_null()) {
        batch.cursor = reply.at("cursor").get<std::string>();
    }
    if (!reply.at("data").is_null()) {
        batch.data = reply.at("data");
    }
    if (!reply.at("events").is_array() || reply.at("events").size() > health_batch_limit) {
        return failed(source, now, "partial");
    }
    for (const auto& row : reply.at("events")) {
        HealthEvent event{row.at("time").get<std::int64_t>(), row.at("key").get<std::string>(),
                          row.at("kind").get<std::string>(), row.at("provider").get<std::string>(),
                          std::nullopt, row.at("title").get<std::string>(), row.at("detail").get<std::string>(),
                          row.at("facts")};
        if (!row.at("code").is_null()) {
            event.code = row.at("code").get<std::int64_t>();
        }
        batch.events.push_back(std::move(event));
    }
    return batch;
}

HealthBatch run_child(std::string_view source, std::int64_t now, StopSignal& stop) {
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    UniqueHandle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inheritable, PAGE_READWRITE,
                                            0, output_limit, nullptr));
    if (!mapping) {
        return failed(source, now);
    }
    MappingView shared(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, output_limit));
    if (!shared) {
        return failed(source, now);
    }

    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                             JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                             JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = 96ull * 1024 * 1024;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return failed(source, now);
    }

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!size || !InitializeProcThreadAttributeList(list, 1, 0, &size)) {
        return failed(source, now);
    }
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, AttributeCloser> attributes(list);
    auto handle = mapping.get();
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   &handle, sizeof(handle), nullptr, nullptr)) {
        return failed(source, now);
    }

    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        return failed(source, now);
    }
    executable.resize(length);
    std::wstring name(source.begin(), source.end());
    auto arguments = L"\"" + executable + L"\" --internal-health-probe " + name + L" " +
                     std::to_wstring(reinterpret_cast<std::uintptr_t>(mapping.get()));
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = list;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), arguments.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED |
                            BELOW_NORMAL_PRIORITY_CLASS,
                        nullptr, nullptr, &startup.StartupInfo, &info)) {
        return failed(source, now);
    }
    UniqueHandle process(info.hProcess), thread(info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        TerminateProcess(process.get(), 1);  // the suspended probe we just created
        return failed(source, now);
    }

    const auto deadline = std::chrono::steady_clock::now() + probe_timeout;
    while (!stop.requested() && std::chrono::steady_clock::now() < deadline) {
        const auto wait = WaitForSingleObject(process.get(), 1000);
        if (wait == WAIT_TIMEOUT) {
            continue;
        }
        DWORD exit = 1;
        if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(process.get(), &exit) || exit != 0) {
            return failed(source, now);
        }
        std::uint32_t length_out = 0;
        std::memcpy(&length_out, shared.get(), sizeof(length_out));
        if (length_out == 0 || length_out > output_limit - sizeof(length_out)) {
            return failed(source, now);
        }
        const auto* payload = static_cast<const char*>(shared.get()) + sizeof(length_out);
        try {
            return decode(json::parse(payload, payload + length_out), source, now);
        } catch (const json::exception&) {
            return failed(source, now);
        }
    }
    return failed(source, now, stop.requested() ? "cancelled" : "timed_out");
}

void compare_inventory(HealthBatch& batch, const HealthSourceState& previous) {
    if (!batch.data || !batch.data->is_object()) {
        return;
    }
    for (const auto& [list, kind] : {std::pair{"apps", "app_change"}, std::pair{"devices", "driver_change"}}) {
        const auto before = previous.data.is_object() ? previous.data.value(list, json(nullptr)) : json(nullptr);
        const auto timestamp = std::string(list) + "_observed_at";
        if (!batch.data->value(std::string(list) + "_complete", false)) {
            // Keep the latest complete snapshot. A partial list cannot prove that items disappeared.
            (*batch.data)[list] = before;
            (*batch.data)[timestamp] = previous.data.is_object() ? previous.data.value(timestamp, json(nullptr))
                                                                 : json(nullptr);
            continue;
        }
        (*batch.data)[timestamp] = batch.checked_at;
        auto changes = inventory_changes(before, batch.data->at(list), kind, batch.checked_at);
        for (auto& change : changes) {
            if (batch.events.size() == health_batch_limit) {
                (*batch.data)["changes_truncated"] = true;
                break;
            }
            batch.events.push_back(std::move(change));
        }
    }
    if (batch.data->dump(-1, ' ', false, json::error_handler_t::replace).size() > health_snapshot_bytes) {
        batch.state = "partial";
        batch.data.reset();
        batch.events.clear();
    }
}

}  // namespace

std::string health_utf8(std::wstring_view value) {
    if (value.empty() || value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {};
    }
    const auto count = static_cast<int>(value.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count,
                                         nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count, utf8.data(), bytes,
                            nullptr, nullptr) != bytes) {
        return {};
    }
    return utf8;
}

std::int64_t health_unix_seconds(FILETIME file_time) {
    constexpr std::uint64_t epoch = 116444736000000000ull;
    const auto ticks = (static_cast<std::uint64_t>(file_time.dwHighDateTime) << 32) | file_time.dwLowDateTime;
    return ticks < epoch ? 0 : static_cast<std::int64_t>((ticks - epoch) / 10'000'000);
}

std::string health_win_status(HRESULT result) {
    if (result == E_ACCESSDENIED || result == HRESULT_FROM_WIN32(ERROR_PRIVILEGE_NOT_HELD) ||
        result == static_cast<HRESULT>(0x80041003L)) {  // WBEM_E_ACCESS_DENIED
        return "needs_admin";
    }
    if (result == E_NOTIMPL || result == REGDB_E_CLASSNOTREG || result == E_NOINTERFACE ||
        result == static_cast<HRESULT>(0x8004100eL) || result == static_cast<HRESULT>(0x80041010L)) {
        return "unsupported";
    }
    return "unavailable";
}

HealthBatch collect_windows_health(std::string_view source, const HealthSourceState& previous,
                                    std::int64_t now, StopSignal& stop) {
    if (source == "disk_capacity") {
        return read_disk_capacity(now);
    }
    if (!is_slow_probe(source)) {
        return read_windows_events(source, previous, now);
    }
    auto batch = run_child(source, now, stop);
    if (source == "inventory") {
        compare_inventory(batch, previous);
    }
    return batch;
}

int run_windows_health_probe(std::string_view source, std::string_view inherited_mapping) {
    std::uintptr_t handle = 0;
    const auto* end = inherited_mapping.data() + inherited_mapping.size();
    const auto parsed = std::from_chars(inherited_mapping.data(), end, handle);
    if (!is_slow_probe(source) || parsed.ec != std::errc{} || parsed.ptr != end || handle == 0) {
        return 1;
    }
    UniqueHandle mapping(reinterpret_cast<HANDLE>(handle));
    MappingView shared(MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, output_limit));
    if (!shared) {
        return 1;
    }
    const auto initialized = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(initialized)) {
        return 1;
    }
    int result = 1;
    try {
        const auto batch = collect_in_child(source, unix_now());
        const auto payload = encode(batch).dump(-1, ' ', false, json::error_handler_t::replace);
        if (payload.size() <= output_limit - sizeof(std::uint32_t)) {
            const auto length = static_cast<std::uint32_t>(payload.size());
            auto* memory = static_cast<char*>(shared.get());
            std::memcpy(memory + sizeof(length), payload.data(), length);
            std::memcpy(memory, &length, sizeof(length));
            result = 0;
        }
    } catch (const std::exception&) {
        // The parent reports provider failure without logging private provider input.
    }
    RoUninitialize();
    return result;
}

}  // namespace pc::platform
