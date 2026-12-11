#include "platform/windows_diagnostics.h"

#include "platform/unique_handle.h"
#include "platform/windows_health_probe.h"

#include <oleauto.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <tbs.h>
#include <tlhelp32.h>
#include <wbemidl.h>
#include <iwscapi.h>
#include <wscapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <type_traits>

namespace pc::platform {
namespace {

using Microsoft::WRL::ComPtr;
using nlohmann::json;
using Bstr = std::unique_ptr<wchar_t, decltype(&SysFreeString)>;
using RegistryKey = std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)>;
using ServiceHandle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)>;

struct WmiResult {
    std::string state = "ready";
    json rows = json::array();
    json to_json() const { return {{"state", state}, {"items", rows}}; }
};

struct Property {
    const wchar_t* name;
    const char* field;
};

json wmi_value(IWbemClassObject& object, const wchar_t* name) {
    VARIANT value{};
    if (FAILED(object.Get(name, 0, &value, nullptr, nullptr))) {
        return nullptr;
    }
    struct Cleanup {
        VARIANT& value;
        ~Cleanup() { VariantClear(&value); }
    } guard{value};
    switch (value.vt) {
    case VT_BOOL: return value.boolVal != VARIANT_FALSE;
    case VT_UI1: return value.bVal;
    case VT_UI2: return value.uiVal;
    case VT_UI4: return value.ulVal;
    case VT_I2: return value.iVal;
    case VT_I4: return value.lVal;
    case VT_R4: return value.fltVal;
    case VT_R8: return value.dblVal;
    case VT_BSTR:
        if (value.bstrVal) {
            return health_utf8(std::wstring_view(value.bstrVal, SysStringLen(value.bstrVal)).substr(0, 360));
        }
        return nullptr;
    default: return nullptr;
    }
}

WmiResult wmi(const wchar_t* name_space, const wchar_t* select,
              std::initializer_list<Property> properties, std::size_t limit) {
    WmiResult result;
    ComPtr<IWbemLocator> locator;
    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(locator.GetAddressOf()));
    ComPtr<IWbemServices> service;
    const Bstr path(SysAllocString(name_space), &SysFreeString);
    const Bstr language(SysAllocString(L"WQL"), &SysFreeString);
    const Bstr query(SysAllocString(select), &SysFreeString);
    if (SUCCEEDED(hr)) {
        hr = locator->ConnectServer(path.get(), nullptr, nullptr, nullptr,
                                    WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, service.GetAddressOf());
    }
    if (SUCCEEDED(hr)) {
        hr = CoSetProxyBlanket(service.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                               RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    }
    ComPtr<IEnumWbemClassObject> items;
    if (SUCCEEDED(hr)) {
        hr = service->ExecQuery(language.get(), query.get(), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                nullptr, items.GetAddressOf());
    }
    if (FAILED(hr)) {
        result.state = health_win_status(hr);
        return result;
    }
    while (result.rows.size() < limit) {
        ComPtr<IWbemClassObject> item;
        ULONG count = 0;
        hr = items->Next(1500, 1, item.GetAddressOf(), &count);
        if (FAILED(hr) || hr == WBEM_S_TIMEDOUT) {
            result.state = result.rows.empty() ? health_win_status(hr) : "partial";
            return result;
        }
        if (count == 0 || !item) {
            break;
        }
        auto row = json::object();
        for (const auto& property : properties) {
            row[property.field] = wmi_value(*item.Get(), property.name);
        }
        result.rows.push_back(std::move(row));
    }
    if (result.rows.empty()) {
        result.state = "empty";
    }
    return result;
}

const char* product_health(WSC_SECURITY_PROVIDER_HEALTH health) {
    switch (health) {
    case WSC_SECURITY_PROVIDER_HEALTH_GOOD: return "good";
    case WSC_SECURITY_PROVIDER_HEALTH_POOR: return "poor";
    case WSC_SECURITY_PROVIDER_HEALTH_SNOOZE: return "snoozed";
    case WSC_SECURITY_PROVIDER_HEALTH_NOTMONITORED: return "not_monitored";
    default: return "unknown";
    }
}

const char* product_state(WSC_SECURITY_PRODUCT_STATE state) {
    switch (state) {
    case WSC_SECURITY_PRODUCT_STATE_ON: return "on";
    case WSC_SECURITY_PRODUCT_STATE_OFF: return "off";
    case WSC_SECURITY_PRODUCT_STATE_SNOOZED: return "snoozed";
    case WSC_SECURITY_PRODUCT_STATE_EXPIRED: return "expired";
    default: return "unknown";
    }
}

json security_provider(WSC_SECURITY_PROVIDER type) {
    WSC_SECURITY_PROVIDER_HEALTH health = WSC_SECURITY_PROVIDER_HEALTH_NOTMONITORED;
    const HRESULT status = WscGetSecurityProviderHealth(type, &health);
    ComPtr<IWSCProductList> list;
    HRESULT hr = CoCreateInstance(__uuidof(WSCProductList), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(list.GetAddressOf()));
    if (SUCCEEDED(hr)) {
        hr = list->Initialize(type);
    }
    LONG count = 0;
    if (SUCCEEDED(hr)) {
        hr = list->get_Count(&count);
    }
    auto products = json::array();
    for (LONG i = 0; SUCCEEDED(hr) && i < std::min(count, 20L); ++i) {
        ComPtr<IWscProduct> item;
        if (FAILED(list->get_Item(i, item.GetAddressOf())) || !item) {
            continue;
        }
        BSTR raw = nullptr;
        WSC_SECURITY_PRODUCT_STATE state{};
        const HRESULT read_name = item->get_ProductName(&raw);
        const Bstr name(raw, &SysFreeString);
        const HRESULT read_state = item->get_ProductState(&state);
        products.push_back({
            {"name", SUCCEEDED(read_name) && name ? json(health_utf8(name.get())) : json(nullptr)},
            {"state", SUCCEEDED(read_state) ? product_state(state) : "unknown"},
        });
    }
    return {{"state", status == S_OK || SUCCEEDED(hr) ? "ready" : health_win_status(status)},
            {"health", status == S_OK ? product_health(health) : "unknown"},
            {"product_state", SUCCEEDED(hr) ? "ready" : health_win_status(hr)},
            {"products", std::move(products)}};
}

json secure_boot() {
    FIRMWARE_TYPE firmware{};
    if (GetFirmwareType(&firmware) && firmware == FirmwareTypeBios) {
        return {{"state", "unsupported"}, {"enabled", nullptr}, {"firmware", "bios"}};
    }
    DWORD enabled = 0;
    DWORD bytes = sizeof(enabled);
    const auto result = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State",
                                     L"UEFISecureBootEnabled", RRF_RT_REG_DWORD, nullptr, &enabled, &bytes);
    return {{"state", result == ERROR_SUCCESS ? "ready" : health_win_status(HRESULT_FROM_WIN32(result))},
            {"enabled", result == ERROR_SUCCESS ? json(enabled != 0) : json(nullptr)},
            {"firmware", firmware == FirmwareTypeUefi ? json("uefi") : json(nullptr)}};
}

json tpm() {
    TPM_DEVICE_INFO info{};
    const TBS_RESULT result = Tbsi_GetDeviceInfo(sizeof(info), &info);
    const auto flags = wmi(L"ROOT\\CIMV2\\Security\\MicrosoftTpm",
                           L"SELECT IsEnabled_InitialValue,IsActivated_InitialValue,SpecVersion FROM Win32_Tpm",
                           {{L"IsEnabled_InitialValue", "enabled"}, {L"IsActivated_InitialValue", "activated"},
                            {L"SpecVersion", "specification"}}, 2);
    return {{"state", result == TBS_SUCCESS || result == TBS_E_TPM_NOT_FOUND ? "ready" : "unavailable"},
            {"present", result == TBS_SUCCESS ? json(true) :
                        result == TBS_E_TPM_NOT_FOUND ? json(false) : json(nullptr)},
            {"version", result == TBS_SUCCESS ? json(info.tpmVersion) : json(nullptr)},
            {"configuration", flags.to_json()}};
}

std::wstring windows_directory() {
    std::wstring path(MAX_PATH, L'\0');
    const auto size = GetWindowsDirectoryW(path.data(), static_cast<UINT>(path.size()));
    if (!size || size >= path.size()) {
        return {};
    }
    path.resize(size);
    return path;
}

json minidump_list() {
    const auto path = windows_directory();
    if (path.empty()) {
        return {{"state", "unavailable"}, {"items", json::array()}};
    }
    WIN32_FIND_DATAW info{};
    const auto search = FindFirstFileW((path + L"\\Minidump\\*.dmp").c_str(), &info);
    auto records = json::array();
    if (search == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        const bool empty = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        return {{"state", empty ? "empty" : health_win_status(HRESULT_FROM_WIN32(error))}, {"items", records}};
    }
    struct FindCloser {
        void operator()(void* handle) const { FindClose(handle); }
    };
    const std::unique_ptr<void, FindCloser> owner(search);
    do {
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            const auto bytes = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
            records.push_back({{"file", health_utf8(info.cFileName)}, {"last_write", health_unix_seconds(info.ftLastWriteTime)},
                               {"size_bytes", bytes}});
        }
    } while (records.size() < 96 && FindNextFileW(search, &info));
    return {{"state", records.size() == 96 ? "partial" : records.empty() ? "empty" : "ready"},
            {"items", std::move(records)}};
}

json usb_storage_history() {
    auto entries = json::array();
    constexpr auto path = L"SYSTEM\\CurrentControlSet\\Enum\\USBSTOR";
    HKEY key = nullptr;
    const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key);
    if (opened != ERROR_SUCCESS) {
        return {{"state", opened == ERROR_FILE_NOT_FOUND ? "empty" : health_win_status(HRESULT_FROM_WIN32(opened))},
                {"items", std::move(entries)}};
    }
    const RegistryKey root(key, &RegCloseKey);
    bool complete = true;
    for (DWORD device = 0; device < 128 && entries.size() < 128; ++device) {
        std::array<wchar_t, 256> model{};
        auto length = static_cast<DWORD>(model.size());
        const auto result = RegEnumKeyExW(root.get(), device, model.data(), &length, nullptr, nullptr, nullptr, nullptr);
        if (result == ERROR_NO_MORE_ITEMS) {
            break;
        }
        HKEY raw = nullptr;
        if (result != ERROR_SUCCESS || RegOpenKeyExW(root.get(), model.data(), 0, KEY_READ, &raw) != ERROR_SUCCESS) {
            complete = false;
            continue;
        }
        const RegistryKey group(raw, &RegCloseKey);
        for (DWORD instance = 0; instance < 32 && entries.size() < 128; ++instance) {
            std::array<wchar_t, 256> id{};
            auto count = static_cast<DWORD>(id.size());
            FILETIME changed{};
            const auto read = RegEnumKeyExW(group.get(), instance, id.data(), &count, nullptr, nullptr, nullptr, &changed);
            if (read == ERROR_NO_MORE_ITEMS) {
                break;
            }
            if (read != ERROR_SUCCESS) {
                complete = false;
                continue;
            }
            entries.push_back({{"model", health_utf8(std::wstring_view(model.data(), length))},
                               {"instance", health_utf8(std::wstring_view(id.data(), count))},
                               {"registry_last_write", health_unix_seconds(changed)}});
            if (instance == 31) {
                complete = false;
            }
        }
        if (device == 127) {
            complete = false;
        }
    }
    return {{"state", !complete || entries.size() >= 128 ? "partial" : entries.empty() ? "empty" : "ready"},
            {"items", std::move(entries)}};
}

json time_service() {
    const ServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), &CloseServiceHandle);
    const ServiceHandle service(manager ? OpenServiceW(manager.get(), L"W32Time", SERVICE_QUERY_STATUS) : nullptr,
                                &CloseServiceHandle);
    SERVICE_STATUS state{};
    if (!service || !QueryServiceStatus(service.get(), &state)) {
        return {{"state", health_win_status(HRESULT_FROM_WIN32(GetLastError()))}, {"running", nullptr}};
    }
    return {{"state", "ready"}, {"running", state.dwCurrentState == SERVICE_RUNNING}};
}

struct ProcessIo {
    FILETIME created;
    std::string name;
    std::uint64_t total;
};

std::map<DWORD, ProcessIo> read_process_io() {
    std::map<DWORD, ProcessIo> counters;
    const UniqueHandle all(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!all || !Process32FirstW(all.get(), &entry)) {
        return counters;
    }
    for (unsigned inspected = 0; inspected < 2048; ++inspected) {
        const UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        FILETIME created{}, exited{}, kernel{}, user{};
        IO_COUNTERS io{};
        if (process && GetProcessTimes(process.get(), &created, &exited, &kernel, &user) &&
            GetProcessIoCounters(process.get(), &io)) {
            counters.emplace(entry.th32ProcessID,
                ProcessIo{created, health_utf8(entry.szExeFile), io.ReadTransferCount + io.WriteTransferCount});
        }
        if (!Process32NextW(all.get(), &entry)) {
            break;
        }
    }
    return counters;
}

json process_io_changes(const std::map<DWORD, ProcessIo>& first, const std::map<DWORD, ProcessIo>& second) {
    auto rows = json::array();
    for (const auto& [pid, sample] : second) {
        const auto before = first.find(pid);
        if (before != first.end() && CompareFileTime(&sample.created, &before->second.created) == 0 &&
            sample.total > before->second.total) {
            rows.push_back({{"pid", pid}, {"name", sample.name}, {"read_write_bytes", sample.total - before->second.total}});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const json& a, const json& b) {
        return a.at("read_write_bytes").get<std::uint64_t>() > b.at("read_write_bytes").get<std::uint64_t>();
    });
    if (rows.size() > 10) {
        rows.erase(rows.begin() + 10, rows.end());
    }
    return rows;
}

}  // namespace

HealthBatch read_windows_security(std::int64_t now) {
    const auto encryption = wmi(L"ROOT\\CIMV2\\Security\\MicrosoftVolumeEncryption",
        L"SELECT DriveLetter,ProtectionStatus FROM Win32_EncryptableVolume",
        {{L"DriveLetter", "drive"}, {L"ProtectionStatus", "protection_status"}}, 24);
    const auto licenses = wmi(L"ROOT\\CIMV2",
        L"SELECT LicenseStatus FROM SoftwareLicensingProduct "
        L"WHERE ApplicationID='55c92734-d682-4d71-983e-d6ec3f16059f' AND PartialProductKey IS NOT NULL",
        {{L"LicenseStatus", "status"}}, 20);
    json activation = nullptr;
    for (const auto& entry : licenses.rows) {
        if (entry.at("status").is_number_integer()) {
            activation = entry.at("status") == 1;
            if (activation == true) {
                break;
            }
        }
    }
    return {"security", "ready", now, std::nullopt,
            json{{"antivirus", security_provider(WSC_SECURITY_PROVIDER_ANTIVIRUS)},
                 {"firewall", security_provider(WSC_SECURITY_PROVIDER_FIREWALL)},
                 {"secure_boot", secure_boot()}, {"tpm", tpm()}, {"device_encryption", encryption.to_json()},
                 {"activation", {{"state", licenses.state}, {"activated", activation}}}},
            {}};
}

HealthBatch read_windows_diagnostics(std::int64_t now) {
    const auto reliability = wmi(L"ROOT\\CIMV2",
        L"SELECT TimeGenerated,SystemStabilityIndex FROM Win32_ReliabilityStabilityMetrics",
        {{L"TimeGenerated", "windows_time"}, {L"SystemStabilityIndex", "score"}}, 840);
    const auto restore = wmi(L"ROOT\\DEFAULT",
        L"SELECT SequenceNumber,CreationTime,Description,RestorePointType FROM SystemRestore",
        {{L"SequenceNumber", "id"}, {L"CreationTime", "windows_time"},
         {L"Description", "description"}, {L"RestorePointType", "type"}}, 100);
    return {"diagnostics", "ready", now, std::nullopt,
            json{{"reliability", reliability.to_json()}, {"restore_points", restore.to_json()},
                 {"time_service", time_service()}, {"minidump_files", minidump_list()},
                 {"usb_registry", usb_storage_history()}}, {}};
}

HealthBatch read_slowdown_sample(std::int64_t now) {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER idle = nullptr;
    const auto path = windows_directory();
    bool counter_ok = path.size() >= 2 && PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS;
    if (counter_ok) {
        const auto counter_path = L"\\LogicalDisk(" + path.substr(0, 2) + L")\\% Idle Time";
        counter_ok = PdhAddEnglishCounterW(query, counter_path.c_str(), 0, &idle) == ERROR_SUCCESS &&
                     PdhCollectQueryData(query) == ERROR_SUCCESS;
    }
    const auto first = read_process_io();
    Sleep(1000);
    const auto second = read_process_io();
    json disk_busy = nullptr;
    PDH_FMT_COUNTERVALUE value{};
    if (counter_ok && PdhCollectQueryData(query) == ERROR_SUCCESS &&
        PdhGetFormattedCounterValue(idle, PDH_FMT_DOUBLE, nullptr, &value) == ERROR_SUCCESS &&
        (value.CStatus == PDH_CSTATUS_VALID_DATA || value.CStatus == PDH_CSTATUS_NEW_DATA)) {
        disk_busy = std::clamp(100.0 - value.doubleValue, 0.0, 100.0);
    }
    if (query) {
        PdhCloseQuery(query);
    }
    return {"slowdown", disk_busy.is_null() && second.empty() ? "partial" : "ready", now, std::nullopt,
            json{{"disk_busy_percent", disk_busy}, {"process_io", process_io_changes(first, second)},
                 {"process_io_includes_devices_and_network", true}, {"nominal_sample_seconds", 1}}, {}};
}

HealthBatch read_disk_capacity(std::int64_t now) {
    const auto path = windows_directory();
    ULARGE_INTEGER total{}, free{};
    if (path.empty() || !GetDiskFreeSpaceExW(path.c_str(), nullptr, &total, &free) || total.QuadPart == 0) {
        return {"disk_capacity", "unavailable", now, std::nullopt, std::nullopt, {}};
    }
    const auto used = total.QuadPart - std::min(total.QuadPart, free.QuadPart);
    return {"disk_capacity", "ready", now, std::nullopt,
            json{{"disk_used_percent", 100.0 * static_cast<double>(used) / static_cast<double>(total.QuadPart)},
                 {"total_bytes", total.QuadPart}, {"free_bytes", free.QuadPart}}, {}};
}

}  // namespace pc::platform
