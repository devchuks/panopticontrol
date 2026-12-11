#include "platform/windows_source.h"

#include "core/gpu_usage.h"
#include "platform/platform.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dxgi.h>
#include <iphlpapi.h>
#include <mmsystem.h>
#include <objbase.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <memory>
#include <string_view>

namespace pc {
namespace {

constexpr DWORD max_adapters = 64;
constexpr UINT max_devices = 32;

std::string utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int characters = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), characters,
                                          nullptr, 0, nullptr, nullptr);
    if (bytes == 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), characters, result.data(),
                        bytes, nullptr, nullptr);
    return result;
}

std::uint64_t ticks(const FILETIME& value) {
    return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

std::optional<CpuTimes> cpu_times() {
    // GetSystemTimes reports only the caller's processor group above 64 logical CPUs.
    if (platform::logical_cpu_count() > 64) {
        return std::nullopt;
    }
    FILETIME idle{}, kernel{}, user{};
    if (!GetSystemTimes(&idle, &kernel, &user)) {
        return std::nullopt;
    }
    return CpuTimes{ticks(idle), ticks(kernel), ticks(user)};
}

std::optional<MemoryReading> memory() {
    MEMORYSTATUSEX data{};
    data.dwLength = sizeof(data);
    if (!GlobalMemoryStatusEx(&data) || data.ullAvailPhys > data.ullTotalPhys ||
        data.ullTotalPhys == 0) {
        return std::nullopt;
    }
    return MemoryReading{data.ullTotalPhys - data.ullAvailPhys, data.ullTotalPhys};
}

std::optional<unsigned> battery() {
    SYSTEM_POWER_STATUS power{};
    if (!GetSystemPowerStatus(&power) || (power.BatteryFlag & 128) != 0 ||
        power.BatteryLifePercent > 100) {
        return std::nullopt;
    }
    return power.BatteryLifePercent;
}

std::vector<AdapterCounters> adapter_counters() {
    MIB_IF_TABLE2* pointer = nullptr;
    if (GetIfTable2(&pointer) != NO_ERROR || !pointer) {
        return {};
    }
    const std::unique_ptr<MIB_IF_TABLE2, decltype(&FreeMibTable)> table(pointer, &FreeMibTable);
    std::vector<AdapterCounters> adapters;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp || !row.InterfaceAndOperStatusFlags.HardwareInterface) {
            continue;
        }
        if (adapters.size() >= max_adapters) {
            return {};  // A truncated adapter list would understate the total.
        }
        wchar_t guid[39]{};
        StringFromGUID2(row.InterfaceGuid, guid, static_cast<int>(std::size(guid)));
        adapters.push_back({row.InterfaceLuid.Value, utf8(row.Alias), row.InOctets, row.OutOctets, utf8(guid)});
    }
    return adapters;
}

std::string registry_label(const wchar_t* key, const wchar_t* value) {
    wchar_t text[512]{};
    DWORD bytes = sizeof(text);
    const LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, key, value,
                                        RRF_RT_REG_SZ | RRF_RT_REG_MULTI_SZ, nullptr,
                                        text, &bytes);
    return status == ERROR_SUCCESS ? utf8(text) : std::string{};
}

std::vector<std::string> graphics_names() {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
        return {};
    }
    std::vector<std::string> names;
    for (UINT i = 0; i < max_devices; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, adapter.GetAddressOf()))) {
            break;
        }
        DXGI_ADAPTER_DESC1 description{};
        if (SUCCEEDED(adapter->GetDesc1(&description)) &&
            (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            names.push_back(utf8(description.Description));
        }
    }
    return names;
}

std::vector<std::string> display_names() {
    std::vector<std::string> names;
    for (DWORD i = 0; i < max_devices; ++i) {
        DISPLAY_DEVICEW adapter{};
        adapter.cb = sizeof(adapter);
        if (!EnumDisplayDevicesW(nullptr, i, &adapter, 0)) {
            break;
        }
        if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) == 0) {
            continue;
        }
        for (DWORD j = 0; names.size() < max_devices; ++j) {
            DISPLAY_DEVICEW monitor{};
            monitor.cb = sizeof(monitor);
            if (!EnumDisplayDevicesW(adapter.DeviceName, j, &monitor, 0)) {
                break;
            }
            names.push_back(utf8(monitor.DeviceString));
        }
    }
    return names;
}

std::vector<std::string> audio_names() {
    std::vector<std::string> names;
    for (UINT i = 0, n = std::min(max_devices, waveOutGetNumDevs()); i < n; ++i) {
        WAVEOUTCAPSW caps{};
        if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            names.push_back("Output " + utf8(caps.szPname));
        }
    }
    for (UINT i = 0, n = std::min(max_devices, waveInGetNumDevs()); i < n; ++i) {
        WAVEINCAPSW caps{};
        if (waveInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            names.push_back("Input " + utf8(caps.szPname));
        }
    }
    return names;
}

}  // namespace

// GPU use per adapter, from the same performance counters Task Manager reads. One PDH query
// stays open; each sample collects it once (two collections are needed for a percentage).
struct WindowsSource::Gpus {
    struct Adapter {
        std::string luid;  // "luid_0x..._0x...", lower case, to match counter instance names
        std::string name;
        std::uint64_t dedicated_total = 0;
    };
    std::vector<Adapter> adapters;
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER engine = nullptr;
    PDH_HCOUNTER memory = nullptr;

    Gpus() {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
            return;
        }
        std::vector<std::array<UINT, 4>> ids;
        for (UINT i = 0; i < max_devices; ++i) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(i, adapter.GetAddressOf()))) {
                break;
            }
            DXGI_ADAPTER_DESC1 d{};
            if (FAILED(adapter->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                continue;
            }
            // Hybrid laptops can list the same chip twice (one entry per display path). Keep the first.
            const bool seen = std::any_of(ids.begin(), ids.end(), [&](const auto& id) {
                return id == std::array<UINT, 4>{d.VendorId, d.DeviceId, d.SubSysId, d.Revision};
            });
            if (seen) {
                continue;
            }
            ids.push_back({d.VendorId, d.DeviceId, d.SubSysId, d.Revision});
            char luid[40];
            std::snprintf(luid, sizeof luid, "luid_0x%08lx_0x%08lx",
                          static_cast<unsigned long>(d.AdapterLuid.HighPart),
                          static_cast<unsigned long>(d.AdapterLuid.LowPart));
            adapters.push_back({luid, utf8(d.Description), d.DedicatedVideoMemory});
        }
        if (adapters.empty() || PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
            query = nullptr;
            return;
        }
        if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engine) != ERROR_SUCCESS) {
            engine = nullptr;
        }
        if (PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &memory) != ERROR_SUCCESS) {
            memory = nullptr;
        }
        PdhCollectQueryData(query);  // the baseline for the first percentage
    }
    ~Gpus() {
        if (query) {
            PdhCloseQuery(query);
        }
    }
    Gpus(const Gpus&) = delete;
    Gpus& operator=(const Gpus&) = delete;

    // All current instances of a counter, names lower-cased. Empty if it has no valid data yet.
    static std::vector<std::pair<std::string, double>> values(PDH_HCOUNTER counter) {
        std::vector<std::pair<std::string, double>> out;
        if (!counter) {
            return out;
        }
        constexpr DWORD format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
        DWORD bytes = 0;
        DWORD count = 0;
        if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, nullptr) != PDH_MORE_DATA) {
            return out;
        }
        std::vector<std::uint64_t> buffer(bytes / sizeof(std::uint64_t) + 1);  // aligned storage
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, items) != ERROR_SUCCESS) {
            return out;
        }
        out.reserve(count);
        for (DWORD i = 0; i < count; ++i) {
            const auto status = items[i].FmtValue.CStatus;
            if (status != PDH_CSTATUS_VALID_DATA && status != PDH_CSTATUS_NEW_DATA) {
                continue;
            }
            std::string name = utf8(items[i].szName);
            std::transform(name.begin(), name.end(), name.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            out.emplace_back(std::move(name), items[i].FmtValue.doubleValue);
        }
        return out;
    }

    std::optional<ProcessGpuUse> per_process;  // filled by sample()

    std::vector<GpuReading> sample() {
        per_process.reset();
        std::vector<GpuReading> out;
        out.reserve(adapters.size());
        for (const auto& a : adapters) {
            out.push_back({a.name, std::nullopt, std::nullopt, a.dedicated_total});
        }
        if (!query || PdhCollectQueryData(query) != ERROR_SUCCESS) {
            return out;
        }
        const auto engines = values(engine);
        const auto busy = gpu_usage_by_adapter(engines);
        const auto used = values(memory);
        if (!engines.empty()) {
            ProcessGpuUse use;
            for (const auto& a : adapters) {
                use.adapters.push_back(a.name);
            }
            for (const auto& [pid, by_adapter] : gpu_usage_by_process(engines)) {
                std::vector<double> row(adapters.size(), 0.0);
                for (const auto& [key, value] : by_adapter) {
                    for (std::size_t i = 0; i < adapters.size(); ++i) {
                        if (key.rfind(adapters[i].luid, 0) == 0) {
                            row[i] = std::max(row[i], value);
                        }
                    }
                }
                use.by_pid.emplace(pid, std::move(row));
            }
            per_process = std::move(use);
        }
        for (std::size_t i = 0; i < adapters.size(); ++i) {
            const auto& luid = adapters[i].luid;
            if (!engines.empty()) {
                double top = 0;  // an adapter with no busy engine listed is idle
                for (const auto& [key, value] : busy) {
                    if (key.rfind(luid, 0) == 0) {
                        top = std::max(top, value);
                    }
                }
                out[i].usage_percent = top;
            }
            for (const auto& [key, value] : used) {
                if (key.rfind(luid, 0) == 0) {
                    out[i].dedicated_used = out[i].dedicated_used.value_or(0) + static_cast<std::uint64_t>(value);
                }
            }
        }
        return out;
    }
};

WindowsSource::WindowsSource() : gpus_(std::make_unique<Gpus>()) {}
WindowsSource::~WindowsSource() = default;

RawReadings WindowsSource::sample() {
    return sample(sample_adapters());
}

std::vector<AdapterCounters> WindowsSource::sample_adapters() {
    return adapter_counters();
}

RawReadings WindowsSource::sample(std::vector<AdapterCounters> adapters) {
    RawReadings raw{std::chrono::steady_clock::now(), std::chrono::system_clock::now(),
                    cpu_times(), memory(), battery(), std::move(adapters), gpus_->sample()};
    raw.process_gpus = std::move(gpus_->per_process);
    return raw;
}

SystemInfo WindowsSource::system_info() {
    return {registry_label(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString"),
            platform::logical_cpu_count(), memory(),
            registry_label(L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BIOSVersion"),
            graphics_names(), display_names(), audio_names()};
}

}  // namespace pc
