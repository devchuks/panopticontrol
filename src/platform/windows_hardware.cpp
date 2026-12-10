#include "platform/windows_hardware.h"

#include "platform/unique_handle.h"

#include <winioctl.h>
#include <initguid.h>
#include <poclass.h>
#include <setupapi.h>

#include <nvme.h>

#include <powrprof.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace pc {
namespace {

using platform::UniqueHandle;
using namespace std::chrono;


constexpr DWORD max_interfaces = 64;

struct CloseDeviceList {
    void operator()(void* list) const { SetupDiDestroyDeviceInfoList(list); }
};

template<typename Visit>
bool visit_interfaces(const GUID& kind, Visit visit) {
    const auto devices = SetupDiGetClassDevsW(&kind, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) return false;
    const std::unique_ptr<void, CloseDeviceList> close_devices(devices);

    bool complete = true;
    for (DWORD index = 0; index < max_interfaces; ++index) {
        SP_DEVICE_INTERFACE_DATA interface_data{};
        interface_data.cbSize = sizeof(interface_data);
        if (!SetupDiEnumDeviceInterfaces(devices, nullptr, &kind, index, &interface_data)) {
            return complete && GetLastError() == ERROR_NO_MORE_ITEMS;
        }

        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, nullptr, 0, &bytes, nullptr);
        if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || bytes > 32768) {
            complete = false;
            continue;
        }
        auto buffer = std::make_unique<std::byte[]>(bytes);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.get());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, detail, bytes, nullptr, nullptr)) {
            complete = false;
            continue;
        }
        complete &= visit(detail->DevicePath);
    }
    return false;
}

template<typename Input, typename Output>
bool query(HANDLE handle, DWORD code, Input& input, Output& output) {
    DWORD returned = 0;
    return DeviceIoControl(handle, code, &input, sizeof(input), &output, sizeof(output), &returned, nullptr) &&
           returned == sizeof(output);
}

BatteryReading sample_battery() {
    BatteryReading reading;
    SYSTEM_POWER_STATUS system{};
    if (GetSystemPowerStatus(&system)) {
        if (system.ACLineStatus != 255) reading.plugged_in = system.ACLineStatus == 1;
        if (system.BatteryFlag != 255) {
            reading.present = (system.BatteryFlag & 128) == 0;
            if (*reading.present) reading.charging = (system.BatteryFlag & 8) != 0;
        }
        if (system.BatteryLifePercent <= 100) reading.charge_percent = system.BatteryLifePercent;
        if (system.BatteryLifeTime != DWORD(-1)) reading.remaining_seconds = system.BatteryLifeTime;
    }

    std::vector<BatteryPack> packs;
    const bool complete = visit_interfaces(GUID_DEVICE_BATTERY, [&](const wchar_t* path) {
        UniqueHandle handle(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!handle) return false;

        ULONG timeout = 0;
        BATTERY_QUERY_INFORMATION info{};
        if (!query(handle.get(), IOCTL_BATTERY_QUERY_TAG, timeout, info.BatteryTag)) return false;
        if (info.BatteryTag == BATTERY_TAG_INVALID) return true;
        info.InformationLevel = BatteryInformation;
        BATTERY_INFORMATION details{};
        if (!query(handle.get(), IOCTL_BATTERY_QUERY_INFORMATION, info, details)) return false;
        if ((details.Capabilities & BATTERY_SYSTEM_BATTERY) == 0 ||
            (details.Capabilities & BATTERY_IS_SHORT_TERM) != 0) return true;

        BatteryPack pack;
        pack.relative = (details.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0;
        pack.design_capacity = details.DesignedCapacity;
        pack.full_charge_capacity = details.FullChargedCapacity;

        BATTERY_WAIT_STATUS wait{};
        wait.BatteryTag = info.BatteryTag;
        BATTERY_STATUS status{};
        if (query(handle.get(), IOCTL_BATTERY_QUERY_STATUS, wait, status)) {
            pack.current_capacity = status.Capacity;
            pack.rate = status.Rate;
        }
        packs.push_back(pack);
        return true;
    });
    if (complete) add_battery_pack_readings(reading, packs);
    return reading;
}

std::optional<NvmeHealth> drive_health(HANDLE handle) {
    static_assert(sizeof(NVME_HEALTH_INFO_LOG) == 512);
    constexpr auto input_offset = offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters);
    constexpr auto output_offset = offsetof(STORAGE_PROTOCOL_DATA_DESCRIPTOR, ProtocolSpecificData);
    alignas(STORAGE_PROTOCOL_DATA_DESCRIPTOR) std::array<std::uint8_t,
        input_offset + sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + sizeof(NVME_HEALTH_INFO_LOG)> buffer{};

    STORAGE_PROPERTY_QUERY property{};
    property.PropertyId = StorageAdapterProtocolSpecificProperty;
    property.QueryType = PropertyStandardQuery;
    std::memcpy(buffer.data(), &property, input_offset);
    STORAGE_PROTOCOL_SPECIFIC_DATA protocol{};
    protocol.ProtocolType = ProtocolTypeNvme;
    protocol.DataType = NVMeDataTypeLogPage;
    protocol.ProtocolDataRequestValue = NVME_LOG_PAGE_HEALTH_INFO;
    protocol.ProtocolDataRequestSubValue = 0xffffffff;
    protocol.ProtocolDataOffset = sizeof(protocol);
    protocol.ProtocolDataLength = sizeof(NVME_HEALTH_INFO_LOG);
    std::memcpy(buffer.data() + input_offset, &protocol, sizeof(protocol));

    DWORD bytes = 0;
    if (!DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, buffer.data(),
                         static_cast<DWORD>(buffer.size()), buffer.data(),
                         static_cast<DWORD>(buffer.size()), &bytes, nullptr) ||
        bytes < sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR) || bytes > buffer.size()) return std::nullopt;

    STORAGE_PROTOCOL_DATA_DESCRIPTOR result{};
    std::memcpy(&result, buffer.data(), sizeof(result));
    const auto& data = result.ProtocolSpecificData;
    if (result.Version != sizeof(result) || result.Size != sizeof(result) ||
        data.ProtocolType != ProtocolTypeNvme || data.DataType != NVMeDataTypeLogPage ||
        data.ProtocolDataOffset < sizeof(data) || data.ProtocolDataOffset > bytes - output_offset ||
        data.ProtocolDataLength < sizeof(NVME_HEALTH_INFO_LOG)) return std::nullopt;

    const auto start = output_offset + data.ProtocolDataOffset;
    if (data.ProtocolDataLength > bytes - start) return std::nullopt;
    return decode_nvme_health(std::span(buffer).subspan(start, data.ProtocolDataLength));
}

std::optional<std::vector<NvmeDrive>> sample_drives() {
    std::vector<NvmeDrive> drives;
    const bool complete = visit_interfaces(GUID_DEVINTERFACE_DISK, [&](const wchar_t* path) {
        // Both of these storage IOCTLs permit a handle opened for metadata only.
        UniqueHandle handle(CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!handle) return false;

        STORAGE_PROPERTY_QUERY query_device{};
        query_device.PropertyId = StorageDeviceProperty;
        std::array<char, 1024> buffer{};
        DWORD bytes = 0;
        if (!DeviceIoControl(handle.get(), IOCTL_STORAGE_QUERY_PROPERTY, &query_device, sizeof(query_device),
                             buffer.data(), static_cast<DWORD>(buffer.size()), &bytes, nullptr) ||
            bytes < sizeof(STORAGE_DEVICE_DESCRIPTOR) || bytes > buffer.size()) return false;
        const auto descriptor_bytes = bytes;
        STORAGE_DEVICE_DESCRIPTOR descriptor{};
        std::memcpy(&descriptor, buffer.data(), sizeof(descriptor));
        if (descriptor.BusType != BusTypeNvme) return true;

        STORAGE_DEVICE_NUMBER number{};
        if (!DeviceIoControl(handle.get(), IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
                             &number, sizeof(number), &bytes, nullptr) || bytes != sizeof(number)) return false;

        std::string model;
        const auto offset = descriptor.ProductIdOffset;
        if (offset >= offsetof(STORAGE_DEVICE_DESCRIPTOR, RawDeviceProperties) && offset < descriptor_bytes) {
            const auto first = buffer.begin() + offset;
            const auto end = std::find(first, buffer.begin() + descriptor_bytes, '\0');
            model.assign(first, end);
            for (auto& part : model) {
                if (part < ' ' || part > '~') part = '?';
            }
            const auto last_character = model.find_last_not_of(' ');
            model.resize(last_character == std::string::npos ? 0 : last_character + 1);
        }
        drives.push_back({number.DeviceNumber, std::move(model), drive_health(handle.get())});
        return true;
    });
    if (!complete && drives.empty()) return std::nullopt;
    std::sort(drives.begin(), drives.end(), [](const auto& left, const auto& right) {
        return left.disk_number < right.disk_number;
    });
    return drives;
}

std::optional<std::string> utf8(std::wstring_view value) {
    const auto length = static_cast<int>(value.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string converted(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
                            converted.data(), bytes, nullptr, nullptr) != bytes) return {};
    return converted;
}

std::optional<WindowsPowerPlan> active_power_plan() {
    GUID* active = nullptr;
    if (PowerGetActiveScheme(nullptr, &active) != ERROR_SUCCESS) return {};
    const std::unique_ptr<GUID, decltype(&LocalFree)> scheme(active, &LocalFree);
    if (!scheme) return {};

    std::array<wchar_t, 39> guid{};
    if (StringFromGUID2(*scheme, guid.data(), static_cast<int>(guid.size())) != guid.size()) return {};
    auto id = utf8(std::wstring_view(guid.data() + 1, guid.size() - 3));  // omit braces and NUL
    if (!id) return {};
    std::transform(id->begin(), id->end(), id->begin(), [](char part) {
        return part >= 'A' && part <= 'F' ? static_cast<char>(part + 'a' - 'A') : part;
    });

    std::array<wchar_t, 256> name{};
    DWORD bytes = static_cast<DWORD>(sizeof(name));
    std::optional<std::string> display_name;
    if (PowerReadFriendlyName(nullptr, scheme.get(), nullptr, nullptr,
                              reinterpret_cast<UCHAR*>(name.data()), &bytes) == ERROR_SUCCESS) {
        const auto end = std::find(name.begin(), name.end(), L'\0');
        display_name = utf8(std::wstring_view(name.data(), static_cast<std::size_t>(end - name.begin())));
    }
    return WindowsPowerPlan{std::move(*id), std::move(display_name)};
}

std::optional<std::string> lenovo_charge_mode() {
    wchar_t value[24]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     LR"(Software\Lenovo\VantageService\AddinData\IdeaNotebookAddin)",
                     L"BatteryChargeMode", RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS) return {};
    const std::wstring_view mode(value);
    if (mode == L"Storage") return "conservation";
    if (mode == L"Quick") return "rapid_charge";
    if (mode == L"Normal") return "normal";
    return {};
}

}  // namespace

HardwareSnapshot WindowsHardware::sample() {
    current_.battery = sample_battery();
    current_.lenovo_charge_mode = lenovo_charge_mode();
    current_.windows_power_plan = active_power_plan();
    current_.sampled_at = floor<seconds>(system_clock::now()).time_since_epoch().count();
    if (steady_clock::now() >= next_drive_poll_) {
        current_.nvme_drives = sample_drives();
        current_.drives_sampled_at = floor<seconds>(system_clock::now()).time_since_epoch().count();
        next_drive_poll_ = steady_clock::now() + minutes(1);
    }
    return current_;
}

}  // namespace pc
