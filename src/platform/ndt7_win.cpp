#include "platform/windows_network.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <string_view>
#include <vector>

namespace pc::platform {
namespace {

using nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::size_t locate_limit = 96 * 1024;
constexpr std::uint64_t transfer_limit = 512ull * 1024 * 1024;
constexpr wchar_t protocol[] = L"net.measurementlab.ndt.v7";

struct Http {
    HINTERNET value = nullptr;
    ~Http() { if (value) WinHttpCloseHandle(value); }
    Http(const Http&) = delete;
    Http& operator=(const Http&) = delete;
    explicit Http(HINTERNET handle) : value(handle) {}
    explicit operator bool() const { return value != nullptr; }
};

struct Endpoint {
    std::wstring host;
    std::wstring path;
};

std::optional<Endpoint> measurement_endpoint(const json& urls, std::string_view direction) {
    const auto path = std::string("/ndt/v7/") + std::string(direction);
    const auto entry = urls.find("wss://" + path);
    if (entry == urls.end() || !entry->is_string()) return {};
    const auto& url = entry->get_ref<const std::string&>();
    if (url.size() > 4400 || !url.starts_with("wss://")) return {};
    const auto slash = url.find('/', 6);
    if (slash == std::string::npos) return {};
    const auto host = url.substr(6, slash - 6);
    if (host.size() > 253 || !host.ends_with(".measurement-lab.org") ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") != std::string::npos) return {};
    const auto resource = url.substr(slash);
    if (!resource.starts_with(path + "?access_token=") || resource.size() <= path.size() + 14 ||
        std::any_of(resource.begin(), resource.end(), [](unsigned char ch) {
            return ch < 0x21 || ch > 0x7e || ch == '#' || ch == '\\';
        })) return {};
    return Endpoint{std::wstring(host.begin(), host.end()), std::wstring(resource.begin(), resource.end())};
}

bool configure(HINTERNET request) {
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    return WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
}

bool response(HINTERNET request, DWORD expected) {
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) return false;
    DWORD actual = 0;
    DWORD size = sizeof(actual);
    return WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &actual, &size, WINHTTP_NO_HEADER_INDEX) && actual == expected;
}

json locate(HINTERNET session, std::stop_token stop) {
    Http connection(WinHttpConnect(session, L"locate.measurementlab.net", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return nullptr;
    Http request(WinHttpOpenRequest(connection.value, L"GET", L"/v2/nearest/ndt/ndt7", nullptr,
                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (stop.stop_requested() || !request || !configure(request.value) || !response(request.value, 200))
        return nullptr;
    std::string body;
    const auto deadline = Clock::now() + 5s;
    while (body.size() < locate_limit && !stop.stop_requested() && Clock::now() < deadline) {
        std::array<char, 4096> chunk{};
        DWORD bytes = 0;
        if (!WinHttpReadData(request.value, chunk.data(), static_cast<DWORD>(chunk.size()), &bytes)) break;
        if (bytes == 0) return json::parse(body, nullptr, false);
        if (body.size() + bytes > locate_limit) break;
        body.append(chunk.data(), bytes);
    }
    return nullptr;
}

struct Transfer {
    std::uint64_t bytes = 0;
    double seconds = 0.0;
    const char* state = "unavailable";

    json value() const {
        return {{"state", state}, {"bytes", bytes}, {"seconds", seconds},
                {"mbps", seconds > 0.0 && bytes > 0
                    ? json(static_cast<double>(bytes) * 8 / seconds / 1'000'000) : json(nullptr)}};
    }
};

bool negotiated_protocol(HINTERNET request) {
    wchar_t name[128]{};
    DWORD bytes = sizeof(name);
    return WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Sec-WebSocket-Protocol", name, &bytes,
                               WINHTTP_NO_HEADER_INDEX) && std::wstring_view(name) == protocol;
}

Transfer transfer(HINTERNET session, const Endpoint& endpoint, bool upload, std::stop_token stop) {
    if (stop.stop_requested()) return {0, 0, "cancelled"};
    Http connection(WinHttpConnect(session, endpoint.host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return {};
    Http request(WinHttpOpenRequest(connection.value, L"GET", endpoint.path.c_str(), nullptr,
                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE));
    if (!request || !configure(request.value) ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
        !WinHttpAddRequestHeaders(request.value, L"Sec-WebSocket-Protocol: net.measurementlab.ndt.v7",
                                  static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD) ||
        stop.stop_requested() || !response(request.value, 101) || !negotiated_protocol(request.value)) return {};
    Http socket(WinHttpWebSocketCompleteUpgrade(request.value, 0));
    if (!socket) return {};
    DWORD close_timeout = 500;
    WinHttpSetOption(socket.value, WINHTTP_OPTION_WEB_SOCKET_CLOSE_TIMEOUT, &close_timeout, sizeof(close_timeout));

    std::vector<unsigned char> buffer(64 * 1024);
    if (upload && BCryptGenRandom(nullptr, buffer.data(), static_cast<ULONG>(buffer.size()),
                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    Transfer result;
    result.state = "ok";
    const auto started = Clock::now();
    const auto deadline = started + (upload ? 10s : 11s);
    for (DWORD block = 8192; Clock::now() < deadline && !stop.stop_requested(); ) {
        if (upload) {
            const DWORD error = WinHttpWebSocketSend(socket.value, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                                      buffer.data(), block);
            if (error != NO_ERROR) {
                result.state = "interrupted";
                break;
            }
            result.bytes += block;
            if (result.bytes > 8ull * block && block < buffer.size()) block *= 2;
        } else {
            DWORD bytes = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
            const DWORD error = WinHttpWebSocketReceive(socket.value, buffer.data(),
                                                        static_cast<DWORD>(buffer.size()), &bytes, &type);
            if (error != NO_ERROR) {
                result.state = "interrupted";
                break;
            }
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
            if (type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE ||
                type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) result.bytes += bytes;
        }
        if (result.bytes >= transfer_limit) {
            result.state = "data_limit";
            break;
        }
    }
    result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
    if (stop.stop_requested()) {
        result.state = "cancelled";
    } else {
        WinHttpWebSocketClose(socket.value, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    }
    return result;
}

}  // namespace

json network_ndt7(std::stop_token stop, const NetworkReport& report) {
    if (stop.stop_requested()) return {{"state", "cancelled"}};
    Http session(WinHttpOpen(L"Panopticontrol NDT7/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.value, 3000, 3500, 1500, 2000))
        return {{"state", "unavailable"}};
    report({{"phase", "locating"}});
    const auto answer = locate(session.value, stop);
    if (stop.stop_requested()) return {{"state", "cancelled"}};
    if (!answer.is_object() || !answer.contains("results") || !answer["results"].is_array())
        return {{"state", "locate_failed"}};
    for (const auto& server : answer["results"]) {
        if (!server.is_object() || !server.contains("urls") || !server["urls"].is_object()) continue;
        const auto download = measurement_endpoint(server["urls"], "download");
        const auto upload = measurement_endpoint(server["urls"], "upload");
        if (!download || !upload || download->host != upload->host) continue;
        report({{"phase", "download"}});
        const auto received = transfer(session.value, *download, false, stop);
        if (stop.stop_requested()) return {{"state", "cancelled"}};
        report({{"phase", "upload"}, {"download", received.value()}});
        const auto sent = transfer(session.value, *upload, true, stop);
        const auto state = stop.stop_requested() ? "cancelled" :
                           received.bytes == 0 && sent.bytes == 0 ? "test_failed" :
                           received.bytes == 0 || sent.bytes == 0 ? "partial" : "ok";
        return {{"state", state}, {"download", received.value()}, {"upload", sent.value()},
                {"upload_basis", "client_bytes"}};
    }
    return {{"state", "no_compatible_server"}};
}

}  // namespace pc::platform
