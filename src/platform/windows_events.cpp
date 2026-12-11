#include "platform/windows_events.h"

#include "platform/windows_health_probe.h"

#include <objbase.h>
#include <werapi.h>
#include <winevt.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <string_view>

namespace pc::platform {
namespace {

using nlohmann::json;

struct EventCloser {
    void operator()(void* value) const { EvtClose(value); }
};

using EventHandle = std::unique_ptr<void, EventCloser>;

struct Query {
    std::string_view source;
    const wchar_t* channel;
    const wchar_t* filter;
};

constexpr Query queries[] = {
    {"system_events", L"System",
     L"*[System[(Level=1 or Level=2 or EventID=12 or EventID=13 or EventID=41 or EventID=42 "
     L"or EventID=107 or EventID=1074 or EventID=6008 or EventID=1201 or EventID=1202 "
     L"or (Provider[@Name='Microsoft-Windows-Time-Service'] and (EventID=35 or EventID=36 or EventID=37 or EventID=47)) "
     L"or (EventID=1 and Provider[@Name='Microsoft-Windows-Power-Troubleshooter']))"
     L" and TimeCreated[timediff(@SystemTime) <= 7776000000]]]"},
    {"application_events", L"Application",
     L"*[System[(Level=1 or Level=2 or EventID=1000 or EventID=1001 or EventID=1002 "
     L"or EventID=26226 or EventID=26227 or EventID=1033 or EventID=1034 or EventID=11707 or EventID=11724)"
     L" and TimeCreated[timediff(@SystemTime) <= 7776000000]]]"},
    {"boot_events", L"Microsoft-Windows-Diagnostics-Performance/Operational",
     L"*[System[(EventID>=100 and EventID<=110) and TimeCreated[timediff(@SystemTime) <= 7776000000]]]"},
    {"device_events", L"Microsoft-Windows-Kernel-PnP/Configuration",
     L"*[System[EventID=400 and TimeCreated[timediff(@SystemTime) <= 7776000000]]]"},
    {"usb_events", L"Microsoft-Windows-Partition/Diagnostic",
     L"*[System[EventID=1006 and TimeCreated[timediff(@SystemTime) <= 7776000000]]]"},
};

constexpr std::array fields{
    std::pair{L"Event/EventData/Data[@Name='BugcheckCode']", "stop_code"},
    std::pair{L"Event/EventData/Data[@Name='BugcheckParameter1']", "parameter_1"},
    std::pair{L"Event/EventData/Data[@Name='param1']", "param1"},
    std::pair{L"Event/EventData/Data[@Name='AppName']", "application"},
    std::pair{L"Event/EventData/Data[@Name='ExceptionCode']", "exception_code"},
    std::pair{L"Event/EventData/Data[@Name='BootTime']", "boot_ms"},
    std::pair{L"Event/EventData/Data[@Name='MainPathBootTime']", "main_boot_ms"},
    std::pair{L"Event/EventData/Data[@Name='BootPostBootTime']", "post_boot_ms"},
    std::pair{L"Event/EventData/Data[@Name='BootIsDegradation']", "boot_degraded"},
    std::pair{L"Event/EventData/Data[@Name='TotalTime']", "elapsed_ms"},
    std::pair{L"Event/EventData/Data[@Name='DegradationTime']", "degradation_ms"},
    std::pair{L"Event/EventData/Data[@Name='FriendlyName']", "friendly_name"},
    std::pair{L"Event/EventData/Data[@Name='DriverName']", "driver"},
    std::pair{L"Event/EventData/Data[@Name='DriverVersion']", "driver_version"},
    std::pair{L"Event/EventData/Data[@Name='DriverProvider']", "driver_provider"},
    std::pair{L"Event/EventData/Data[@Name='DeviceInstanceId']", "device"},
    std::pair{L"Event/EventData/Data[@Name='BusType']", "bus_type"},
    std::pair{L"Event/EventData/Data[@Name='Model']", "model"},
    std::pair{L"Event/EventData/Data[@Name='WakeSourceText']", "wake_source"},
};

std::string event_status(DWORD error) {
    return error == ERROR_EVT_CHANNEL_NOT_FOUND ? "unsupported" : health_win_status(HRESULT_FROM_WIN32(error));
}

// Event properties include pointers into the backing buffer. Read their values before this
// buffer goes out of scope or is reused for the next event.
const EVT_VARIANT* render(EVT_HANDLE context, EVT_HANDLE event, std::vector<std::uint64_t>& buffer,
                          DWORD& count) {
    constexpr DWORD max_bytes = 64 * 1024;
    DWORD used = 0;
    if (buffer.empty()) {
        buffer.resize(128);
    }
    if (!EvtRender(context, event, EvtRenderEventValues, static_cast<DWORD>(buffer.size() * 8),
                   buffer.data(), &used, &count)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || used > max_bytes) {
            return nullptr;
        }
        buffer.resize((used + 7) / 8);
        if (!EvtRender(context, event, EvtRenderEventValues, static_cast<DWORD>(buffer.size() * 8),
                       buffer.data(), &used, &count)) {
            return nullptr;
        }
    }
    return reinterpret_cast<const EVT_VARIANT*>(buffer.data());
}

json rendered_facts(EVT_HANDLE context, EVT_HANDLE event, std::vector<std::uint64_t>& buffer) {
    auto facts = json::object();
    DWORD count = 0;
    const auto* property = context ? render(context, event, buffer, count) : nullptr;
    if (!property) {
        return facts;
    }
    for (std::size_t i = 0; i < std::min<std::size_t>(fields.size(), count); ++i) {
        const auto& p = property[i];
        const auto* key = fields[i].second;
        switch (p.Type) {
        case EvtVarTypeString:
            if (p.StringVal) {
                facts[key] = health_utf8(std::wstring_view(p.StringVal).substr(0, 160));
            }
            break;
        case EvtVarTypeUInt16: facts[key] = p.UInt16Val; break;
        case EvtVarTypeUInt32:
        case EvtVarTypeHexInt32: facts[key] = p.UInt32Val; break;
        case EvtVarTypeUInt64:
        case EvtVarTypeHexInt64: facts[key] = p.UInt64Val; break;
        case EvtVarTypeInt32: facts[key] = p.Int32Val; break;
        case EvtVarTypeBoolean: facts[key] = p.BooleanVal != FALSE; break;
        default: break;
        }
    }
    return facts;
}

std::string event_message(EVT_HANDLE event, const std::wstring& provider,
                          std::map<std::wstring, EventHandle>& publishers) {
    if (provider.empty()) {
        return {};
    }
    auto publisher = publishers.find(provider);
    if (publisher == publishers.end()) {
        if (publishers.size() >= 32) {
            return {};
        }
        publisher = publishers.emplace(provider, EventHandle(
            EvtOpenPublisherMetadata(nullptr, provider.c_str(), nullptr, 0, 0))).first;
    }
    const auto metadata = publisher->second.get();
    if (!metadata) {
        return {};
    }
    DWORD chars = 0;
    EvtFormatMessage(metadata, event, 0, 0, nullptr, EvtFormatMessageEvent, 0, nullptr, &chars);
    if (chars == 0 || chars > 16384) {
        return {};
    }
    std::wstring text(chars, L'\0');
    if (!EvtFormatMessage(metadata, event, 0, 0, nullptr, EvtFormatMessageEvent, chars, text.data(), &chars)) {
        return {};
    }
    return health_utf8(std::wstring_view(text.c_str()).substr(0, 1024));
}

std::string_view classify(std::string_view source, std::wstring_view provider, unsigned id, unsigned level) {
    if (source == "boot_events") return "boot_performance";
    if (source == "device_events") return "driver_change";
    if (source == "usb_events") return "usb";
    if (provider == L"Microsoft-Windows-Kernel-General" && id == 12) return "boot";
    if (provider == L"Microsoft-Windows-Kernel-General" && id == 13) return "shutdown";
    if (provider == L"Microsoft-Windows-Kernel-Power") {
        if (id == 41) return "unexpected_shutdown";
        if (id == 42) return "sleep";
        if (id == 107) return "wake";
    }
    if (provider == L"Microsoft-Windows-Power-Troubleshooter" && id == 1) return "wake";
    if (provider == L"Microsoft-Windows-Time-Service" && (id == 35 || id == 36 || id == 37 || id == 47)) {
        return "clock_sync";
    }
    if (provider == L"Microsoft-Windows-MemoryDiagnostics-Results" && (id == 1201 || id == 1202)) {
        return "memory_test";
    }
    if (id == 1001 && (provider == L"Microsoft-Windows-WER-SystemErrorReporting" || provider == L"BugCheck")) {
        return "blue_screen";
    }
    if ((provider == L"Application Error" && id == 1000) || (provider == L"Application Hang" && id == 1002)) {
        return "crash";
    }
    if ((provider == L"Wininit" || provider == L"Microsoft-Windows-Wininit") && id == 1001) return "disk_check";
    if ((provider == L"Chkdsk" || provider == L"Microsoft-Windows-Chkdsk") && (id == 26226 || id == 26227)) {
        return "disk_check";
    }
    if (provider == L"MsiInstaller" && (id == 1033 || id == 1034 || id == 11707 || id == 11724)) return "app_change";
    // WUA history is the source for successful update records. Keep any independent System errors.
    if (level == 1 || level == 2) return "error";
    return {};
}

std::string guid_text(const GUID& id) {
    wchar_t text[40]{};
    return StringFromGUID2(id, text, static_cast<int>(std::size(text))) > 0 ? health_utf8(text) : "";
}

struct WerCloser {
    void operator()(void* value) const { WerStoreClose(value); }
};

struct WerStringCloser {
    void operator()(const wchar_t* value) const { WerFreeString(value); }
};

void read_archive(REPORT_STORE_TYPES kind, json& rows, bool& partial, bool& available, HRESULT& failure,
                  std::int64_t now) {
    HREPORTSTORE opened = nullptr;
    const auto hr = WerStoreOpen(kind, &opened);
    if (FAILED(hr) || !opened) {
        failure = hr;
        partial = true;
        return;
    }
    available = true;
    const std::unique_ptr<void, WerCloser> archive(opened);
    PCWSTR raw_key = nullptr;
    HRESULT result = WerStoreGetFirstReportKey(archive.get(), &raw_key);
    for (std::size_t count = 0; SUCCEEDED(result) && raw_key; ++count) {
        const std::unique_ptr<const wchar_t, WerStringCloser> key(raw_key);
        if (count >= 120 || rows.size() >= 200) {
            partial = true;
            break;
        }
        WER_REPORT_METADATA_V3 info{};
        const auto metadata = WerStoreQueryReportMetadataV3(archive.get(), key.get(), &info);
        const std::unique_ptr<const wchar_t, WerStringCloser> file_names(info.FileNames);
        if (SUCCEEDED(metadata)) {
            const auto at = health_unix_seconds(info.CreationTime);
            if (at >= now - health_retention_seconds && at > 0) {
                rows.push_back({{"id", guid_text(info.ReportId)}, {"time", at},
                                {"name", health_utf8(info.ApplicationName)},
                                {"event_name", health_utf8(info.Signature.EventName)},
                                {"path", health_utf8(info.ApplicationPath)},
                                {"retained_files", info.NumberOfFiles}});
            }
        } else {
            partial = true;
        }
        raw_key = nullptr;
        result = WerStoreGetNextReportKey(archive.get(), &raw_key);
    }
}

}  // namespace

HealthBatch read_windows_events(std::string_view source, const HealthSourceState& previous, std::int64_t now) {
    HealthBatch batch{std::string(source), "ready", now, std::nullopt, std::nullopt, {}};
    const Query* query = nullptr;
    for (const auto& config : queries) {
        if (config.source == source) {
            query = &config;
        }
    }
    if (!query) {
        batch.state = "unsupported";
        return batch;
    }

    EventHandle search(EvtQuery(nullptr, query->channel, query->filter, EvtQueryChannelPath | EvtQueryReverseDirection));
    if (!search) {
        batch.state = event_status(GetLastError());
        return batch;
    }
    EventHandle system(EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem));
    if (!system) {
        batch.state = event_status(GetLastError());
        return batch;
    }
    std::array<LPCWSTR, fields.size()> paths{};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        paths[i] = fields[i].first;
    }
    EventHandle data(EvtCreateRenderContext(static_cast<DWORD>(paths.size()), paths.data(), EvtRenderContextValues));
    std::vector<std::uint64_t> system_buffer, data_buffer;
    std::map<std::wstring, EventHandle> publishers;
    for (std::size_t i = 0; i <= health_batch_limit; ++i) {
        EVT_HANDLE raw = nullptr;
        DWORD returned = 0;
        if (!EvtNext(search.get(), 1, &raw, 250, 0, &returned)) {
            if (const auto error = GetLastError(); error != ERROR_NO_MORE_ITEMS) {
                if (batch.events.empty()) {
                    batch.state = event_status(error);
                } else {
                    batch.state = "partial";
                }
                batch.cursor.reset();
            }
            break;
        }
        EventHandle event(raw);
        DWORD count = 0;
        const auto* values = render(system.get(), event.get(), system_buffer, count);
        if (!values || count < EvtSystemPropertyIdEND ||
            values[EvtSystemTimeCreated].Type != EvtVarTypeFileTime ||
            values[EvtSystemEventRecordId].Type != EvtVarTypeUInt64 ||
            values[EvtSystemEventID].Type != EvtVarTypeUInt16 ||
            !values[EvtSystemProviderName].StringVal) {
            batch.state = "partial";
            continue;
        }
        const auto ticks = values[EvtSystemTimeCreated].FileTimeVal;
        const auto sequence = values[EvtSystemEventRecordId].UInt64Val;
        const auto key = std::to_string(sequence) + '/' + std::to_string(ticks);
        if (key == previous.cursor) {
            break;
        }
        if (i == health_batch_limit) {
            batch.state = "partial";
            batch.data = {{"history_gap_possible", true}};
            break;
        }
        if (!batch.cursor) {
            batch.cursor = key;
        }
        const auto at = health_unix_seconds({static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)});
        const auto id = values[EvtSystemEventID].UInt16Val;
        const auto level = values[EvtSystemLevel].Type == EvtVarTypeByte ? values[EvtSystemLevel].ByteVal : 0;
        const std::wstring provider(values[EvtSystemProviderName].StringVal);
        const auto kind = classify(source, provider, id, level);
        if (kind.empty() || at == 0) {
            continue;
        }
        auto facts = rendered_facts(data.get(), event.get(), data_buffer);
        if (kind == "usb" && facts.value("bus_type", json(nullptr)) != json(7) &&
            facts.value("bus_type", json(nullptr)) != json("7")) {
            continue;
        }
        facts["level"] = level;
        if (kind == "blue_screen" && !facts.contains("stop_code")) {
            const auto parameter = facts.value("param1", std::string{});
            if (parameter.starts_with("0x")) {
                facts["stop_code"] = parameter.substr(0, parameter.find(' '));
            }
        }
        auto message = event_message(event.get(), provider, publishers);
        auto title = facts.value("application", std::string{});
        if (title.empty()) {
            title = facts.value("driver", facts.value("model", facts.value("friendly_name", std::string{})));
        }
        if (title.empty()) {
            const auto end = message.find_first_of("\r\n");
            title = message.substr(0, std::min(end, static_cast<std::size_t>(300)));
        }
        if (title.empty()) {
            title = health_utf8(provider) + " event " + std::to_string(id);
        }
        batch.events.push_back({at, key, std::string(kind), health_utf8(provider), id, std::move(title),
                                std::move(message), std::move(facts)});
    }
    return batch;
}

HealthBatch read_wer_reports(std::int64_t now) {
    HealthBatch batch{"wer_crashes", "ready", now, std::nullopt, std::nullopt, {}};
    auto rows = json::array();
    bool partial = false;
    bool available = false;
    HRESULT failure = E_FAIL;
    for (const auto archive : {E_STORE_USER_ARCHIVE, E_STORE_MACHINE_ARCHIVE}) {
        read_archive(archive, rows, partial, available, failure, now);
    }
    if (available) {
        batch.state = partial ? "partial" : rows.empty() ? "empty" : "ready";
        batch.data = std::move(rows);
    } else {
        batch.state = health_win_status(failure);
    }
    return batch;
}

}  // namespace pc::platform
