#include "platform/windows_inventory.h"

#include "platform/windows_health_probe.h"

#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <setupapi.h>

#include <roapi.h>
#include <windows.applicationmodel.h>
#include <windows.management.deployment.h>
#include <winstring.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <memory>
#include <type_traits>

namespace pc::platform {
namespace {

using Microsoft::WRL::ComPtr;
using nlohmann::json;
using RegistryKey = std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)>;

struct DeviceSetCloser {
    void operator()(void* set) const { SetupDiDestroyDeviceInfoList(set); }
};

std::string registry_text(HKEY key, const wchar_t* name) {
    std::array<wchar_t, 512> value{};
    DWORD size = static_cast<DWORD>(sizeof(value));
    const auto result = RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &size);
    return result == ERROR_SUCCESS ? health_utf8(std::wstring_view(value.data()).substr(0, 240)) : "";
}

bool hidden_component(HKEY key) {
    DWORD flag = 0;
    DWORD size = sizeof(flag);
    return RegGetValueW(key, nullptr, L"SystemComponent", RRF_RT_REG_DWORD, nullptr, &flag, &size) ==
               ERROR_SUCCESS && flag == 1;
}

bool read_app_key(HKEY hive, REGSAM view, std::string_view scope, json& apps) {
    HKEY raw = nullptr;
    const auto path = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    const LSTATUS opened = RegOpenKeyExW(hive, path, 0, KEY_READ | view, &raw);
    if (opened == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (opened != ERROR_SUCCESS) {
        return false;
    }
    const RegistryKey root(raw, &RegCloseKey);
    for (DWORD i = 0; i < 2200 && apps.size() < 1800; ++i) {
        std::array<wchar_t, 256> key{};
        auto count = static_cast<DWORD>(key.size());
        const auto item = RegEnumKeyExW(root.get(), i, key.data(), &count, nullptr, nullptr, nullptr, nullptr);
        if (item == ERROR_NO_MORE_ITEMS) {
            return true;
        }
        if (item != ERROR_SUCCESS) {
            return false;
        }
        HKEY child = nullptr;
        const auto result = RegOpenKeyExW(root.get(), key.data(), 0, KEY_READ | view, &child);
        if (result == ERROR_FILE_NOT_FOUND) {
            continue;  // the app disappeared during enumeration
        }
        if (result != ERROR_SUCCESS) {
            return false;
        }
        const RegistryKey app(child, &RegCloseKey);
        auto name = registry_text(app.get(), L"DisplayName");
        if (name.empty() || hidden_component(app.get())) {
            continue;
        }
        const auto id = std::string(scope) + '/' + health_utf8(std::wstring_view(key.data(), count));
        apps.push_back({{"id", id}, {"name", std::move(name)}, {"version", registry_text(app.get(), L"DisplayVersion")},
                        {"publisher", registry_text(app.get(), L"Publisher")},
                        {"install_date", registry_text(app.get(), L"InstallDate")}, {"scope", scope}});
    }
    return false;
}

struct PackageText {
    HSTRING value = nullptr;
    ~PackageText() { WindowsDeleteString(value); }
    std::string utf8() const {
        UINT32 length = 0;
        const auto* characters = WindowsGetStringRawBuffer(value, &length);
        return health_utf8(std::wstring_view(characters, length).substr(0, 240));
    }
};

bool read_store_apps(json& apps) {
    namespace model = ABI::Windows::ApplicationModel;
    constexpr wchar_t name[] = L"Windows.Management.Deployment.PackageManager";
    HSTRING_HEADER header{};
    HSTRING class_name = nullptr;
    ComPtr<IInspectable> instance;
    ComPtr<ABI::Windows::Management::Deployment::IPackageManager> manager;
    if (FAILED(WindowsCreateStringReference(name, static_cast<UINT32>(std::size(name) - 1), &header, &class_name)) ||
        FAILED(RoActivateInstance(class_name, instance.GetAddressOf())) || FAILED(instance.As(&manager))) {
        return false;
    }
    ComPtr<__FIIterable_1_Windows__CApplicationModel__CPackage> list;
    ComPtr<__FIIterator_1_Windows__CApplicationModel__CPackage> cursor;
    boolean more = false;
    if (FAILED(manager->FindPackagesByUserSecurityId(nullptr, list.GetAddressOf())) || !list ||
        FAILED(list->First(cursor.GetAddressOf())) || !cursor ||
        FAILED(cursor->get_HasCurrent(&more))) {
        return false;
    }

    bool complete = true;
    for (std::size_t i = 0; more; ++i) {
        if (i >= 1800 || apps.size() >= 1800) {
            return false;
        }
        ComPtr<model::IPackage> package;
        if (FAILED(cursor->get_Current(package.GetAddressOf())) || !package) {
            return false;
        }
        boolean framework = false;
        boolean resource = false;
        package->get_IsFramework(&framework);
        ComPtr<model::IPackage2> extra;
        if (SUCCEEDED(package.As(&extra))) {
            extra->get_IsResourcePackage(&resource);
        }
        if (!framework && !resource) {
            ComPtr<model::IPackageId> id;
            model::PackageVersion version{};
            PackageText family, title;
            if (FAILED(package->get_Id(id.GetAddressOf())) || !id ||
                FAILED(id->get_FamilyName(&family.value)) || FAILED(id->get_Version(&version))) {
                complete = false;
            } else {
                if (extra) {
                    extra->get_DisplayName(&title.value);
                }
                if (!title.value) {
                    id->get_Name(&title.value);
                }
                ABI::Windows::Foundation::DateTime date{};
                ComPtr<model::IPackage3> dates;
                if (SUCCEEDED(package.As(&dates))) {
                    dates->get_InstalledDate(&date);
                }
                const auto ticks = static_cast<std::uint64_t>(date.UniversalTime);
                const auto installed = health_unix_seconds({static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)});
                apps.push_back({{"id", "store/" + family.utf8()}, {"name", title.utf8()},
                                {"version", std::to_string(version.Major) + '.' + std::to_string(version.Minor) + '.' +
                                            std::to_string(version.Build) + '.' + std::to_string(version.Revision)},
                                {"installed_at", installed > 0 ? json(installed) : json(nullptr)}, {"scope", "store"}});
            }
        }
        if (FAILED(cursor->MoveNext(&more))) {
            return false;
        }
    }
    return complete;
}

std::string device_text(HDEVINFO set, SP_DEVINFO_DATA& device, const DEVPROPKEY& key) {
    std::array<wchar_t, 512> value{};
    DEVPROPTYPE type = 0;
    if (!SetupDiGetDevicePropertyW(set, &device, &key, &type, reinterpret_cast<PBYTE>(value.data()),
                                  static_cast<DWORD>(sizeof(value)), nullptr, 0) || type != DEVPROP_TYPE_STRING) {
        return {};
    }
    return health_utf8(std::wstring_view(value.data()).substr(0, 240));
}

json device_date(HDEVINFO set, SP_DEVINFO_DATA& device, const DEVPROPKEY& key) {
    FILETIME time{};
    DEVPROPTYPE type = 0;
    if (!SetupDiGetDevicePropertyW(set, &device, &key, &type, reinterpret_cast<PBYTE>(&time),
                                  sizeof(time), nullptr, 0) || type != DEVPROP_TYPE_FILETIME) {
        return nullptr;
    }
    const auto at = health_unix_seconds(time);
    return at > 0 ? json(at) : json(nullptr);
}

bool read_active_devices(json& devices) {
    const auto raw = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (raw == INVALID_HANDLE_VALUE) {
        return false;
    }
    const std::unique_ptr<void, DeviceSetCloser> set(raw);
    for (DWORD i = 0; i < 1800; ++i) {
        SP_DEVINFO_DATA info{};
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(set.get(), i, &info)) {
            return GetLastError() == ERROR_NO_MORE_ITEMS;
        }
        std::array<wchar_t, MAX_DEVICE_ID_LEN> id{};
        if (!SetupDiGetDeviceInstanceIdW(set.get(), &info, id.data(), static_cast<DWORD>(id.size()), nullptr)) {
            return false;
        }
        auto name = device_text(set.get(), info, DEVPKEY_Device_FriendlyName);
        if (name.empty()) {
            name = device_text(set.get(), info, DEVPKEY_Device_DeviceDesc);
        }
        ULONG flags = 0;
        ULONG problem = 0;
        const auto result = CM_Get_DevNode_Status(&flags, &problem, info.DevInst, 0);
        const char* state = result != CR_SUCCESS ? "unknown" :
                            (flags & DN_HAS_PROBLEM) != 0 ? "problem" :
                            (flags & DN_STARTED) != 0 ? "started" : "present";
        devices.push_back({
            {"id", health_utf8(id.data())}, {"name", std::move(name)},
            {"class", device_text(set.get(), info, DEVPKEY_Device_Class)},
            {"provider", device_text(set.get(), info, DEVPKEY_Device_DriverProvider)},
            {"version", device_text(set.get(), info, DEVPKEY_Device_DriverVersion)},
            {"driver", device_text(set.get(), info, DEVPKEY_Device_DriverInfPath)},
            {"driver_date", device_date(set.get(), info, DEVPKEY_Device_DriverDate)},
            {"installed_at", device_date(set.get(), info, DEVPKEY_Device_InstallDate)},
            {"state", state}, {"problem_code", result == CR_SUCCESS ? json(problem) : json(nullptr)},
        });
    }
    return false;
}

void sort_inventory(json& entries) {
    std::sort(entries.begin(), entries.end(), [](const json& a, const json& b) {
        return a.at("id").get_ref<const std::string&>() < b.at("id").get_ref<const std::string&>();
    });
    const auto end = std::unique(entries.begin(), entries.end(), [](const json& a, const json& b) {
        return a.at("id") == b.at("id");
    });
    entries.erase(end, entries.end());
}

}  // namespace

HealthBatch read_windows_inventory(std::int64_t now) {
    HealthBatch batch{"inventory", "ready", now, std::nullopt, std::nullopt, {}};
    auto apps = json::array();
    auto devices = json::array();
    const bool desktop64 = read_app_key(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, "machine64", apps);
    const bool desktop32 = read_app_key(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, "machine32", apps);
    const bool current_user = read_app_key(HKEY_CURRENT_USER, 0, "user", apps);
    const bool store = read_store_apps(apps);
    const bool device_inventory = read_active_devices(devices);
    sort_inventory(apps);
    sort_inventory(devices);
    auto snapshot = json{{"apps", std::move(apps)}, {"devices", std::move(devices)},
                         {"apps_complete", desktop64 && desktop32 && current_user && store},
                         {"devices_complete", device_inventory}};
    if (!snapshot.at("apps_complete").get<bool>() || !device_inventory) {
        batch.state = "partial";
    }
    if (snapshot.dump(-1, ' ', false, json::error_handler_t::replace).size() > health_snapshot_bytes) {
        batch.state = "partial";
        return batch;
    }
    batch.data = std::move(snapshot);
    return batch;
}

}  // namespace pc::platform
