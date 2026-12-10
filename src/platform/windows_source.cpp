#include "platform/windows_source.h"

#include "platform/platform.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dxgi.h>
#include <iphlpapi.h>
#include <mmsystem.h>
#include <wrl/client.h>

#include <algorithm>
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
        adapters.push_back({row.InterfaceLuid.Value, utf8(row.Alias), row.InOctets, row.OutOctets});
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

RawReadings WindowsSource::sample() {
    return {std::chrono::steady_clock::now(), std::chrono::system_clock::now(),
            cpu_times(), memory(), battery(), adapter_counters()};
}

SystemInfo WindowsSource::system_info() {
    return {registry_label(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString"),
            platform::logical_cpu_count(), memory(),
            registry_label(L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BIOSVersion"),
            graphics_names(), display_names(), audio_names()};
}

}  // namespace pc
