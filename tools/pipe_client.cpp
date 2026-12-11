// Talks to a running Panopticontrol service over its pipe and prints each message as one JSON line.
//
//   panopticontrol-pipe-client [--pipe NAME] [--subscribe a,b] [--request METHOD] [--params JSON] [--seconds N]
//
// Examples:
//   panopticontrol-pipe-client --request system_info
//   panopticontrol-pipe-client --subscribe readings,status --seconds 12
// Exit codes: 0 ok, 1 bad arguments, 2 could not connect, 3 protocol problem.

#include "platform/pipe_client_win.h"

#include <cstdio>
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

}  // namespace

int main(int argc, char* argv[]) {
    using namespace pc;
    using namespace std::chrono_literals;
    std::wstring pipe_name = L"\\\\.\\pipe\\Panopticontrol";
    std::vector<std::string> topics;
    std::string method;
    nlohmann::json params = nlohmann::json::object();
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
        } else if (arg == "--params" && has_value) {
            params = nlohmann::json::parse(argv[++i], nullptr, false);
            if (!params.is_object()) {
                std::fputs("--params requires a JSON object\n", stderr);
                return 1;
            }
        } else if (arg == "--seconds" && has_value) {
            seconds = std::stoi(argv[++i]);
        } else {
            std::fputs("usage: panopticontrol-pipe-client [--pipe NAME] [--subscribe a,b] [--request METHOD] "
                       "[--seconds N]\n",
                       stderr);
            return 1;
        }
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
        client->send(nlohmann::json{{"type", "request"}, {"id", 1}, {"method", method}, {"params", params}}.dump());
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
        if (message->find("\"type\":\"response\"") != std::string::npos) {
            got_response = true;
        }
    }
    return 0;
}
