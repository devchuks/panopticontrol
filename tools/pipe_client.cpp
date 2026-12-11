// Talks to a running Panopticontrol service over its pipe and prints each message as one JSON line.
//
//   panopticontrol-pipe-client [--pipe NAME] [--subscribe a,b] [--request METHOD] [--params JSON] [--seconds N]
//
// Examples:
//   panopticontrol-pipe-client --request system_info
//   panopticontrol-pipe-client --subscribe readings,status --seconds 12
// Exit codes: 0 ok, 1 bad arguments, 2 could not connect, 3 protocol problem.

#include "platform/pipe_client_win.h"
#include "core/health.h"

#include <array>
#include <charconv>
#include <cstdio>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> out;
    std::stringstream in(text);
    for (std::string part; std::getline(in, part, ',');) {
        if (!part.empty()) {
            out.push_back(part);
        }
    }
    return out;
}

std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

std::optional<std::string> read_import() {
    std::string output;
    std::array<char, 4096> chunk{};
    while (const auto count = std::fread(chunk.data(), 1, chunk.size(), stdin)) {
        if (count > pc::health_snapshot_bytes - output.size()) {
            return std::nullopt;
        }
        output.append(chunk.data(), count);
    }
    return std::ferror(stdin) ? std::nullopt : std::optional(std::move(output));
}

void usage() {
    std::fputs("usage: panopticontrol-pipe-client [--pipe NAME] [--subscribe a,b] [--request METHOD] "
               "[--params-json JSON] [--seconds N]\n"
               "       panopticontrol-pipe-client [--pipe NAME] --import-winget EXIT_CODE < LIST\n",
               stderr);
}

}  // namespace

int main(int argc, char* argv[]) {
    using namespace pc;
    using namespace std::chrono_literals;
    std::wstring pipe_name = L"\\\\.\\pipe\\Panopticontrol";
    std::vector<std::string> topics;
    std::string method;
    auto params = nlohmann::json::object();
    bool have_params = false;
    std::optional<std::int64_t> import_exit;
    int seconds = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        const bool has_value = i + 1 < argc;
        if (arg == "--pipe" && has_value) {
            pipe_name = widen(argv[++i]);
        } else if (arg == "--subscribe" && has_value) {
            topics = split(argv[++i]);
        } else if (arg == "--request" && has_value) {
            method = argv[++i];
        } else if ((arg == "--params-json" || arg == "--params") && has_value) {
            const std::string_view raw(argv[++i]);
            params = nlohmann::json::parse(raw, nullptr, false);
            if (!params.is_object()) {
                usage();
                return 1;
            }
            have_params = true;
        } else if (arg == "--import-winget" && has_value) {
            const std::string_view raw(argv[++i]);
            std::int64_t value = 0;
            const auto* end = raw.data() + raw.size();
            const auto parsed = std::from_chars(raw.data(), end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end ||
                value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::uint32_t>::max()) {
                usage();
                return 1;
            }
            import_exit = value;
        } else if (arg == "--seconds" && has_value) {
            seconds = std::stoi(argv[++i]);
        } else {
            usage();
            return 1;
        }
    }
    if (import_exit) {
        if (!method.empty() || have_params) {
            usage();
            return 1;
        }
        auto output = read_import();
        if (!output) {
            std::fputs("Could not read the WinGet output within its size limit.\n", stderr);
            return 1;
        }
        method = "winget_import";
        params = {{"output", std::move(*output)}, {"exit_code", *import_exit}};
    } else if (have_params && method.empty()) {
        usage();
        return 1;
    }

    DWORD error = 0;
    auto client = platform::PipeClient::connect(pipe_name, error);
    if (!client) {
        std::fprintf(stderr, "could not connect (Windows error %lu)\n", error);
        return 2;
    }
    std::fprintf(stderr, "server program: %ls\n", client->server_program().c_str());

    client->send(nlohmann::json{{"type", "hello"}, {"version", ipc::protocol_version}}.dump());
    const auto welcome = client->receive(5s);
    if (!welcome) {
        std::fputs("no reply to hello\n", stderr);
        return 3;
    }
    std::printf("%s\n", welcome->c_str());
    if (!topics.empty()) {
        client->send(nlohmann::json{{"type", "subscribe"}, {"topics", topics}}.dump());
    }
    if (!method.empty()) {
        const auto request = nlohmann::json{{"type", "request"}, {"id", 1}, {"method", method},
                                           {"params", params}};
        if (!client->send(request.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))) {
            std::fputs("Could not send the request.\n", stderr);
            return 3;
        }
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    bool got_response = method.empty();
    while (!client->closed()) {
        const auto now = std::chrono::steady_clock::now();
        if (got_response && now >= deadline) {
            break;
        }
        const auto wait = got_response ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                                       : std::chrono::milliseconds(5000);
        const auto message = client->receive(wait);
        if (!message) {
            if (!got_response) {
                std::fputs("no response\n", stderr);
                return 3;
            }
            continue;
        }
        std::printf("%s\n", message->c_str());
        std::fflush(stdout);
        const auto decoded = nlohmann::json::parse(*message, nullptr, false);
        if (decoded.is_object() && decoded.value("type", "") == "error") {
            return 3;
        }
        if (decoded.is_object() && decoded.value("type", "") == "response") {
            got_response = true;
        }
    }
    return 0;
}
