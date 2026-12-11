#include "platform/windows_network.h"
#include "platform/unique_handle.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <objbase.h>
#include <wlanapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

namespace pc::platform {
namespace {

using nlohmann::json;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr ULONG buffer_limit = 4 * 1024 * 1024;

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const auto length = static_cast<int>(text.size());
    const auto bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), bytes, nullptr, nullptr);
    return out;
}

std::string address_text(const SOCKADDR_INET& address) {
    wchar_t text[INET6_ADDRSTRLEN]{};
    if (address.si_family == AF_INET) {
        InetNtopW(AF_INET, &address.Ipv4.sin_addr, text, std::size(text));
    } else if (address.si_family == AF_INET6) {
        InetNtopW(AF_INET6, &address.Ipv6.sin6_addr, text, std::size(text));
    }
    auto result = utf8(text);
    if (address.si_family == AF_INET6 && address.Ipv6.sin6_scope_id != 0) {
        result += '%' + std::to_string(address.Ipv6.sin6_scope_id);
    }
    return result;
}

SOCKADDR_INET socket_address(const SOCKADDR* address) {
    SOCKADDR_INET result{};
    if (address && address->sa_family == AF_INET) {
        std::memcpy(&result.Ipv4, address, sizeof(SOCKADDR_IN));
    } else if (address && address->sa_family == AF_INET6) {
        std::memcpy(&result.Ipv6, address, sizeof(SOCKADDR_IN6));
    }
    return result;
}

std::string guid_text(const GUID& guid) {
    wchar_t buffer[39]{};
    StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer)));
    return utf8(buffer);
}

std::string adapter_id(NET_LUID luid) {
    GUID guid{};
    return ConvertInterfaceLuidToGuid(&luid, &guid) == NO_ERROR ? guid_text(guid) : std::string{};
}

std::vector<std::byte> adapter_addresses() {
    ULONG bytes = 16 * 1024;
    for (int attempt = 0; attempt < 3 && bytes <= buffer_limit; ++attempt) {
        std::vector<std::byte> buffer(bytes);
        const auto status = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS |
            GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_ANYCAST, nullptr,
            reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &bytes);
        if (status == NO_ERROR) return buffer;
        if (status != ERROR_BUFFER_OVERFLOW) break;
    }
    return {};
}

bool is_lan(const IP_ADAPTER_ADDRESSES& adapter) {
    MIB_IF_ROW2 row{};
    row.InterfaceLuid = adapter.Luid;
    return adapter.OperStatus == IfOperStatusUp && GetIfEntry2(&row) == NO_ERROR &&
           row.InterfaceAndOperStatusFlags.HardwareInterface &&
           (adapter.IfType == IF_TYPE_IEEE80211 || adapter.IfType == IF_TYPE_ETHERNET_CSMACD);
}

std::string ipv4(DWORD value) {
    SOCKADDR_INET address{};
    address.Ipv4.sin_family = AF_INET;
    address.Ipv4.sin_addr.s_addr = value;
    return address_text(address);
}

std::string ipv6(const UCHAR* value, DWORD scope) {
    SOCKADDR_INET address{};
    address.Ipv6.sin6_family = AF_INET6;
    address.Ipv6.sin6_scope_id = scope;
    std::memcpy(&address.Ipv6.sin6_addr, value, sizeof(IN6_ADDR));
    return address_text(address);
}

unsigned port(DWORD value) {
    const auto wire = static_cast<unsigned>(value & 0xffff);
    return ((wire & 0xff) << 8) | (wire >> 8);
}

std::string process_name(DWORD pid) {
    UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t path[1024]{};
    DWORD chars = static_cast<DWORD>(std::size(path));
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path, &chars)) return {};
    std::wstring_view name(path, chars);
    const auto slash = name.find_last_of(L"\\/");
    return utf8(slash == std::wstring_view::npos ? name : name.substr(slash + 1));
}

template <typename Table, typename Read, typename Row>
bool collect_table(Read read, Row emit) {
    DWORD bytes = 0;
    if (read(nullptr, &bytes) != ERROR_INSUFFICIENT_BUFFER) return false;
    for (int attempt = 0; attempt < 3 && bytes <= buffer_limit; ++attempt) {
        std::vector<std::byte> buffer(bytes);
        const auto status = read(buffer.data(), &bytes);
        if (status == NO_ERROR) {
            const auto* table = reinterpret_cast<const Table*>(buffer.data());
            const auto max_rows = (buffer.size() - offsetof(Table, table)) / sizeof(table->table[0]);
            if (table->dwNumEntries > max_rows) return false;
            for (DWORD i = 0; i < table->dwNumEntries; ++i) emit(table->table[i]);
            return true;
        }
        if (status != ERROR_INSUFFICIENT_BUFFER) break;
    }
    return false;
}

struct WlanHandle {
    HANDLE value = nullptr;
    ~WlanHandle() { if (value) WlanCloseHandle(value, nullptr); }
};

json wlan_unavailable(DWORD code) {
    return {{"state", code == ERROR_ACCESS_DENIED ? "location_denied" : "unavailable"},
            {"win32_error", code}};
}

std::string ssid_name(const DOT11_SSID& ssid) {
    const auto size = (std::min)(static_cast<std::size_t>(ssid.uSSIDLength), sizeof(ssid.ucSSID));
    std::string text(reinterpret_cast<const char*>(ssid.ucSSID), size);
    if (text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                            static_cast<int>(text.size()), nullptr, 0) > 0) return text;
    constexpr std::string_view digits = "0123456789abcdef";
    std::string hex = "0x";
    for (const unsigned char byte : text) {
        hex += digits[byte >> 4];
        hex += digits[byte & 0xf];
    }
    return hex;
}

std::pair<const char*, ULONG> channel(ULONG khz) {
    const auto mhz = khz / 1000;
    if (mhz == 2484) return {"2.4 GHz", 14};
    if (mhz >= 2412 && mhz <= 2472) return {"2.4 GHz", (mhz - 2407) / 5};
    if (mhz == 5935) return {"6 GHz", 2};
    if (mhz >= 5955 && mhz <= 7115) return {"6 GHz", (mhz - 5950) / 5};
    if (mhz >= 5005 && mhz <= 5895) return {"5 GHz", (mhz - 5000) / 5};
    if (mhz >= 4910 && mhz <= 4980) return {"5 GHz", (mhz - 4000) / 5};
    return {"unknown", 0};
}

struct ScanNotification {
    GUID adapter{};
    std::mutex mutex;
    std::condition_variable_any ready;
    std::optional<bool> complete;
};

void WINAPI wlan_notification(PWLAN_NOTIFICATION_DATA notice, PVOID context) {
    auto& scan = *static_cast<ScanNotification*>(context);
    if (notice->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM ||
        !IsEqualGUID(notice->InterfaceGuid, scan.adapter) ||
        (notice->NotificationCode != wlan_notification_acm_scan_complete &&
         notice->NotificationCode != wlan_notification_acm_scan_fail)) return;
    {
        std::lock_guard lock(scan.mutex);
        scan.complete = notice->NotificationCode == wlan_notification_acm_scan_complete;
    }
    scan.ready.notify_all();
}

json scan_wifi(WlanHandle& handle, const GUID& id, std::stop_token stop) {
    const auto wlan = handle.value;
    ScanNotification notification;
    notification.adapter = id;
    DWORD previous = 0;
    auto status = WlanRegisterNotification(wlan, WLAN_NOTIFICATION_SOURCE_ACM, FALSE,
                                            wlan_notification, &notification, nullptr, &previous);
    if (status != ERROR_SUCCESS) return wlan_unavailable(status);
    status = WlanScan(wlan, &id, nullptr, nullptr, nullptr);
    bool ready = false;
    if (status == ERROR_SUCCESS) {
        std::unique_lock lock(notification.mutex);
        ready = notification.ready.wait_for(lock, stop, 5s, [&] { return notification.complete.has_value(); });
    }
    if (WlanRegisterNotification(wlan, WLAN_NOTIFICATION_SOURCE_NONE, FALSE, nullptr, nullptr,
                                 nullptr, nullptr) != ERROR_SUCCESS) {
        WlanCloseHandle(wlan, nullptr);
        handle.value = nullptr;
        return {{"state", "unavailable"}};
    }
    if (stop.stop_requested()) return {{"state", "cancelled"}};
    if (status != ERROR_SUCCESS) return wlan_unavailable(status);
    if (!ready) return {{"state", "timeout"}};
    if (!notification.complete.value_or(false)) return {{"state", "scan_failed"}};

    PWLAN_BSS_LIST raw = nullptr;
    status = WlanGetNetworkBssList(wlan, &id, nullptr, dot11_BSS_type_any, FALSE, nullptr, &raw);
    const std::unique_ptr<WLAN_BSS_LIST, decltype(&WlanFreeMemory)> list(raw, WlanFreeMemory);
    if (status != ERROR_SUCCESS || !list) return wlan_unavailable(status);
    json nearby = json::array();
    std::map<std::pair<std::string, ULONG>, unsigned> counts;
    unsigned considered = 0;
    for (DWORD i = 0; i < list->dwNumberOfItems && i < 2048; ++i) {
        const auto& bss = list->wlanBssEntries[i];
        const auto [band, number] = channel(bss.ulChCenterFrequency);
        if (number != 0) ++counts[{band, number}];
        if (i < 128) nearby.push_back({{"ssid", ssid_name(bss.dot11Ssid)}, {"band", band},
                                      {"channel", number}, {"rssi_dbm", bss.lRssi}});
        ++considered;
    }
    json channels = json::array();
    for (const auto& [key, value] : counts) {
        channels.push_back({{"band", key.first}, {"channel", key.second}, {"access_points", value}});
    }
    std::optional<ULONG> least_used;
    unsigned lowest = (std::numeric_limits<unsigned>::max)();
    for (const ULONG candidate : {1ul, 6ul, 11ul}) {
        unsigned overlap = 0;
        for (const auto& [key, value] : counts) {
            if (key.first == "2.4 GHz" && key.second + 4 >= candidate && key.second <= candidate + 4)
                overlap += value;
        }
        if (overlap < lowest) {
            lowest = overlap;
            least_used = candidate;
        }
    }
    const bool truncated = list->dwNumberOfItems > nearby.size();
    return {{"state", "ok"}, {"nearby", std::move(nearby)}, {"channels", std::move(channels)},
            {"truncated", truncated},
            {"suggested_2_4_ghz_channel", considered != 0 && least_used ? json(*least_used) : json(nullptr)}};
}

std::string mac_text(const UCHAR* bytes, std::size_t size) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    for (std::size_t i = 0; i < size && i < 8; ++i) {
        if (i != 0) result += ':';
        result += digits[bytes[i] >> 4];
        result += digits[bytes[i] & 0xf];
    }
    return result;
}

std::optional<SOCKADDR_INET> numeric_target(const std::string& text) {
    SOCKADDR_INET result{};
    if (InetPtonA(AF_INET, text.c_str(), &result.Ipv4.sin_addr) == 1) {
        const auto address = ntohl(result.Ipv4.sin_addr.s_addr);
        if (address == 0 || address >= 0xe0000000u || (address & 0xff) == 0xff) return {};
        result.Ipv4.sin_family = AF_INET;
        return result;
    }
    if (InetPtonA(AF_INET6, text.c_str(), &result.Ipv6.sin6_addr) == 1 &&
        !IN6_IS_ADDR_UNSPECIFIED(&result.Ipv6.sin6_addr) &&
        !IN6_IS_ADDR_MULTICAST(&result.Ipv6.sin6_addr) &&
        !IN6_IS_ADDR_LINKLOCAL(&result.Ipv6.sin6_addr) &&
        !IN6_IS_ADDR_V4MAPPED(&result.Ipv6.sin6_addr)) {
        result.Ipv6.sin6_family = AF_INET6;
        return result;
    }
    return {};
}

std::optional<SOCKADDR_INET> default_gateway() {
    MIB_IPFORWARD_TABLE2* raw = nullptr;
    const auto status = GetIpForwardTable2(AF_UNSPEC, &raw);
    const std::unique_ptr<MIB_IPFORWARD_TABLE2, decltype(&FreeMibTable)> routes(raw, FreeMibTable);
    if (status != NO_ERROR || !routes) return {};
    std::optional<SOCKADDR_INET> result;
    auto lowest = (std::numeric_limits<std::uint64_t>::max)();
    for (ULONG i = 0; i < routes->NumEntries; ++i) {
        const auto& row = routes->Table[i];
        if (row.DestinationPrefix.PrefixLength != 0) continue;
        auto candidate = row.NextHop;
        if (candidate.si_family == AF_INET && candidate.Ipv4.sin_addr.s_addr == 0) continue;
        if (candidate.si_family == AF_INET6 && IN6_IS_ADDR_UNSPECIFIED(&candidate.Ipv6.sin6_addr)) continue;
        MIB_IF_ROW2 link{};
        link.InterfaceLuid = row.InterfaceLuid;
        if (GetIfEntry2(&link) != NO_ERROR || link.OperStatus != IfOperStatusUp ||
            !link.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        MIB_IPINTERFACE_ROW metric{};
        metric.InterfaceLuid = row.InterfaceLuid;
        metric.Family = candidate.si_family;
        if (GetIpInterfaceEntry(&metric) != NO_ERROR) continue;
        const auto score = static_cast<std::uint64_t>(metric.Metric) + row.Metric;
        if (score >= lowest) continue;
        if (candidate.si_family == AF_INET6 && IN6_IS_ADDR_LINKLOCAL(&candidate.Ipv6.sin6_addr))
            candidate.Ipv6.sin6_scope_id = row.InterfaceIndex;
        lowest = score;
        result = candidate;
    }
    return result;
}

struct IcmpHandle {
    HANDLE value;
    ~IcmpHandle() { if (value != INVALID_HANDLE_VALUE) IcmpCloseHandle(value); }
};

std::optional<ULONG> echo(SOCKADDR_INET target) {
    constexpr DWORD timeout_ms = 1000;
    std::array<char, 16> payload{};
    alignas(ICMP_ECHO_REPLY) std::array<std::byte, 256> response{};
    if (target.si_family == AF_INET) {
        const IcmpHandle handle{IcmpCreateFile()};
        if (handle.value == INVALID_HANDLE_VALUE) return {};
        const auto replies = IcmpSendEcho(handle.value, target.Ipv4.sin_addr.s_addr,
            payload.data(), static_cast<WORD>(payload.size()), nullptr, response.data(),
            static_cast<DWORD>(response.size()), timeout_ms);
        const auto* reply = reinterpret_cast<const ICMP_ECHO_REPLY*>(response.data());
        if (replies != 0 && reply->Status == IP_SUCCESS) return reply->RoundTripTime;
    } else {
        const IcmpHandle handle{Icmp6CreateFile()};
        if (handle.value == INVALID_HANDLE_VALUE) return {};
        SOCKADDR_IN6 source{};
        source.sin6_family = AF_INET6;
        const auto replies = Icmp6SendEcho2(handle.value, nullptr, nullptr, nullptr, &source, &target.Ipv6,
            payload.data(), static_cast<WORD>(payload.size()), nullptr, response.data(),
            static_cast<DWORD>(response.size()), timeout_ms);
        const auto* reply = reinterpret_cast<const ICMPV6_ECHO_REPLY*>(response.data());
        if (replies != 0 && reply->Status == IP_SUCCESS) return reply->RoundTripTime;
    }
    return {};
}

}  // namespace

json network_connections(const json& filter) {
    const auto want_pid = filter.value("pid", 0ul);
    const auto want_port = filter.value("port", 0u);
    json rows = json::array();
    bool truncated = false;
    std::map<DWORD, std::string> names;
    auto append = [&](const char* protocol, DWORD pid, std::string local, unsigned local_port,
                      std::string remote, unsigned remote_port, DWORD state, bool listening) {
        if ((want_pid && want_pid != pid) || (want_port && want_port != local_port)) return;
        if (rows.size() >= 2048) {
            truncated = true;
            return;
        }
        auto [name, inserted] = names.try_emplace(pid);
        if (inserted) name->second = process_name(pid);
        rows.push_back({{"protocol", protocol}, {"pid", pid}, {"process", name->second},
                        {"local_address", std::move(local)}, {"local_port", local_port},
                        {"remote_address", remote.empty() ? json(nullptr) : json(std::move(remote))},
                        {"remote_port", remote_port == 0 ? json(nullptr) : json(remote_port)},
                        {"tcp_state", state == 0 ? json(nullptr) : json(state)}, {"listening", listening}});
    };
    const auto tcp4 = collect_table<MIB_TCPTABLE_OWNER_PID>(
        [](void* buffer, DWORD* size) {
            return GetExtendedTcpTable(buffer, size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        },
        [&](const MIB_TCPROW_OWNER_PID& row) {
            const bool listening = row.dwState == MIB_TCP_STATE_LISTEN;
            append("tcp4", row.dwOwningPid, ipv4(row.dwLocalAddr), port(row.dwLocalPort),
                   listening ? "" : ipv4(row.dwRemoteAddr), listening ? 0 : port(row.dwRemotePort),
                   row.dwState, listening);
        });
    const auto tcp6 = collect_table<MIB_TCP6TABLE_OWNER_PID>(
        [](void* buffer, DWORD* size) {
            return GetExtendedTcpTable(buffer, size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
        },
        [&](const MIB_TCP6ROW_OWNER_PID& row) {
            const bool listening = row.dwState == MIB_TCP_STATE_LISTEN;
            append("tcp6", row.dwOwningPid, ipv6(row.ucLocalAddr, row.dwLocalScopeId), port(row.dwLocalPort),
                   listening ? "" : ipv6(row.ucRemoteAddr, row.dwRemoteScopeId),
                   listening ? 0 : port(row.dwRemotePort), row.dwState, listening);
        });
    const auto udp4 = collect_table<MIB_UDPTABLE_OWNER_PID>(
        [](void* buffer, DWORD* size) {
            return GetExtendedUdpTable(buffer, size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
        },
        [&](const MIB_UDPROW_OWNER_PID& row) {
            append("udp4", row.dwOwningPid, ipv4(row.dwLocalAddr), port(row.dwLocalPort), {}, 0, 0, false);
        });
    const auto udp6 = collect_table<MIB_UDP6TABLE_OWNER_PID>(
        [](void* buffer, DWORD* size) {
            return GetExtendedUdpTable(buffer, size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0);
        },
        [&](const MIB_UDP6ROW_OWNER_PID& row) {
            append("udp6", row.dwOwningPid, ipv6(row.ucLocalAddr, row.dwLocalScopeId), port(row.dwLocalPort),
                   {}, 0, 0, false);
        });
    return {{"state", tcp4 && tcp6 && udp4 && udp6 ? "ok" : "partial"},
            {"available", {{"tcp4", tcp4}, {"tcp6", tcp6}, {"udp4", udp4}, {"udp6", udp6}}},
            {"truncated", truncated}, {"rows", std::move(rows)}};
}

json network_configuration() {
    const auto buffer = adapter_addresses();
    json dns = json::object();
    json adapters = json::array();
    unsigned count = 0;
    for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data());
         !buffer.empty() && adapter && count < 64; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        ++count;
        const auto id = adapter_id(adapter->Luid);
        json servers = json::array();
        for (auto* address = adapter->FirstDnsServerAddress; address && servers.size() < 32; address = address->Next) {
            auto ip = address_text(socket_address(address->Address.lpSockaddr));
            if (!ip.empty()) servers.push_back(std::move(ip));
        }
        dns[id] = std::move(servers);
        if (is_lan(*adapter)) {
            adapters.push_back({{"id", id}, {"name", utf8(adapter->FriendlyName)}, {"type",
                                adapter->IfType == IF_TYPE_IEEE80211 ? "wifi" : "ethernet"}});
        }
    }
    wchar_t system_path[MAX_PATH]{};
    const UINT system_length = GetSystemDirectoryW(system_path, static_cast<UINT>(std::size(system_path)));
    json hosts = {{"state", "unavailable"}};
    if (system_length > 0 && system_length < std::size(system_path)) {
        const auto path = std::filesystem::path(system_path) / L"drivers/etc/hosts";
        std::ifstream file(path, std::ios::binary);
        if (file) {
            std::string contents(64 * 1024, '\0');
            file.read(contents.data(), static_cast<std::streamsize>(contents.size()));
            contents.resize(static_cast<std::size_t>(file.gcount()));
            if (!file.bad()) {
                const bool truncated = file.peek() != std::char_traits<char>::eof();
                hosts = {{"state", truncated ? "too_large" : "ok"}, {"contents", std::move(contents)}};
            }
        } else {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec) && !ec) hosts = {{"state", "missing"}};
        }
    }
    return {{"dns_state", buffer.empty() ? "unavailable" : "ok"}, {"dns", std::move(dns)},
            {"lan_adapters", std::move(adapters)}, {"hosts", std::move(hosts)}};
}

json network_wifi(bool scan, std::stop_token stop) {
    WlanHandle wlan;
    DWORD version = 0;
    auto status = WlanOpenHandle(2, nullptr, &version, &wlan.value);
    if (status != ERROR_SUCCESS) return wlan_unavailable(status);
    PWLAN_INTERFACE_INFO_LIST raw = nullptr;
    status = WlanEnumInterfaces(wlan.value, nullptr, &raw);
    const std::unique_ptr<WLAN_INTERFACE_INFO_LIST, decltype(&WlanFreeMemory)> interfaces(raw, WlanFreeMemory);
    if (status != ERROR_SUCCESS || !interfaces) return wlan_unavailable(status);
    if (interfaces->dwNumberOfItems == 0) return {{"state", "no_wifi_adapter"}};
    const WLAN_INTERFACE_INFO* selected = &interfaces->InterfaceInfo[0];
    for (DWORD i = 0; i < interfaces->dwNumberOfItems; ++i) {
        if (interfaces->InterfaceInfo[i].isState == wlan_interface_state_connected) {
            selected = &interfaces->InterfaceInfo[i];
            break;
        }
    }
    const auto id = selected->InterfaceGuid;
    if (scan) return scan_wifi(wlan, id, stop);
    json result = {{"state", "disconnected"}, {"adapter", guid_text(id)}};
    if (selected->isState == wlan_interface_state_connected) {
        WLAN_CONNECTION_ATTRIBUTES* connection = nullptr;
        DWORD bytes = 0;
        status = WlanQueryInterface(wlan.value, &id, wlan_intf_opcode_current_connection, nullptr,
                                    &bytes, reinterpret_cast<void**>(&connection), nullptr);
        const std::unique_ptr<WLAN_CONNECTION_ATTRIBUTES, decltype(&WlanFreeMemory)> details(connection, WlanFreeMemory);
        if (status != ERROR_SUCCESS || !details || bytes < sizeof(WLAN_CONNECTION_ATTRIBUTES))
            return wlan_unavailable(status);
        const auto& association = details->wlanAssociationAttributes;
        result = {{"state", "ok"}, {"adapter", guid_text(id)}, {"ssid", ssid_name(association.dot11Ssid)},
                  {"signal_percent", association.wlanSignalQuality}, {"rx_kbps", association.ulRxRate},
                  {"tx_kbps", association.ulTxRate}};
        PWLAN_BSS_LIST list_raw = nullptr;
        status = WlanGetNetworkBssList(wlan.value, &id, nullptr, dot11_BSS_type_any, FALSE, nullptr, &list_raw);
        const std::unique_ptr<WLAN_BSS_LIST, decltype(&WlanFreeMemory)> bss_list(list_raw, WlanFreeMemory);
        if (status == ERROR_SUCCESS && bss_list) {
            for (DWORD i = 0; i < bss_list->dwNumberOfItems && i < 2048; ++i) {
                const auto& bss = bss_list->wlanBssEntries[i];
                if (std::memcmp(bss.dot11Bssid, association.dot11Bssid, sizeof(bss.dot11Bssid)) == 0) {
                    const auto [band, number] = channel(bss.ulChCenterFrequency);
                    result["band"] = band;
                    result["channel"] = number;
                    break;
                }
            }
        }
    }
    PWLAN_PROFILE_INFO_LIST profiles_raw = nullptr;
    status = WlanGetProfileList(wlan.value, &id, nullptr, &profiles_raw);
    const std::unique_ptr<WLAN_PROFILE_INFO_LIST, decltype(&WlanFreeMemory)> profiles(profiles_raw, WlanFreeMemory);
    if (status == ERROR_SUCCESS && profiles) {
        result["saved_profiles"] = json::array();
        for (DWORD i = 0; i < profiles->dwNumberOfItems && i < 128; ++i)
            result["saved_profiles"].push_back(utf8(profiles->ProfileInfo[i].strProfileName));
    }
    return result;
}

json network_discover(const std::string& selected, std::stop_token stop) {
    const auto buffer = adapter_addresses();
    for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data());
         !buffer.empty() && adapter; adapter = adapter->Next) {
        if (adapter_id(adapter->Luid) != selected || !is_lan(*adapter)) continue;
        std::map<std::string, std::string> devices;
        MIB_IPNET_TABLE2* raw = nullptr;
        const auto status = GetIpNetTable2(AF_UNSPEC, &raw);
        const std::unique_ptr<MIB_IPNET_TABLE2, decltype(&FreeMibTable)> neighbors(raw, FreeMibTable);
        if (status == NO_ERROR && neighbors) {
            for (ULONG i = 0; i < neighbors->NumEntries && devices.size() < 254; ++i) {
                const auto& row = neighbors->Table[i];
                if (row.InterfaceLuid.Value == adapter->Luid.Value && row.PhysicalAddressLength == 6 &&
                    row.State >= NlnsStale && !row.IsUnreachable) {
                    devices.try_emplace(address_text(row.Address), mac_text(row.PhysicalAddress, 6));
                }
            }
        }
        unsigned probed = 0;
        bool partial = false;
        const auto deadline = Clock::now() + 12s;
        for (auto* source = adapter->FirstUnicastAddress; source; source = source->Next) {
            const auto local = socket_address(source->Address.lpSockaddr);
            if (local.si_family != AF_INET || source->OnLinkPrefixLength > 30 ||
                source->OnLinkPrefixLength == 0 || source->DadState != IpDadStatePreferred) continue;
            const auto wire = local.Ipv4.sin_addr.s_addr;
            const auto host = ntohl(wire);
            const auto own_prefix = source->OnLinkPrefixLength;
            const auto prefix = (std::max)(24, static_cast<int>(own_prefix));
            const auto mask = (~std::uint32_t{0}) << (32 - prefix);
            const auto first = host & mask;
            const auto last = first | ~mask;
            partial = own_prefix < 24;
            for (auto target = first + 1; target < last && devices.size() < 254; ++target) {
                if (stop.stop_requested() || Clock::now() >= deadline) {
                    partial = true;
                    break;
                }
                if (target == host) continue;
                auto ip = ipv4(htonl(target));
                if (devices.contains(ip)) continue;
                ULONG hardware[2]{};
                ULONG length = sizeof(hardware);
                ++probed;
                if (SendARP(htonl(target), wire, hardware, &length) == NO_ERROR && length == 6)
                    devices.try_emplace(std::move(ip), mac_text(reinterpret_cast<const UCHAR*>(hardware), length));
            }
            break;  // One bounded IPv4 subnet per user action.
        }
        json rows = json::array();
        for (auto& [ip, mac] : devices) rows.push_back({{"address", ip}, {"mac", mac}});
        return {{"state", stop.stop_requested() ? "cancelled" : "ok"}, {"probed", probed},
                {"partial", partial}, {"devices", std::move(rows)}};
    }
    return {{"state", "adapter_unavailable"}};
}

json network_ping(const json& params, std::stop_token stop, const NetworkReport& report) {
    const bool wants_gateway = params.value("router", false);
    const auto literal = params.value("address", std::string{});
    const auto external = literal.empty() ? std::nullopt : numeric_target(literal);
    if (!literal.empty() && !external) return {{"state", "invalid_address"}};
    const auto count = params.value("samples", 6u);
    json points = json::array();
    std::mutex mutex;
    std::condition_variable_any waiting;
    for (unsigned i = 0; i < count && !stop.stop_requested(); ++i) {
        const auto next = Clock::now() + 10s;
        json point = {{"at", std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()}};
        if (wants_gateway) {
            const auto gateway = default_gateway();
            const auto time = gateway ? echo(*gateway) : std::nullopt;
            point["router"] = {{"address", gateway ? json(address_text(*gateway)) : json(nullptr)},
                              {"ms", time ? json(*time) : json(nullptr)}};
        }
        if (external && !stop.stop_requested()) {
            const auto time = echo(*external);
            point["internet"] = {{"address", literal}, {"ms", time ? json(*time) : json(nullptr)}};
        }
        points.push_back(std::move(point));
        report({{"points", points}});
        if (i + 1 < count) {
            std::unique_lock lock(mutex);
            waiting.wait_until(lock, stop, next, [] { return false; });
        }
    }
    return {{"state", stop.stop_requested() ? "cancelled" : "ok"}, {"points", std::move(points)}};
}

}  // namespace pc::platform
