#pragma once

// The message format between the service and the window (and any other local client).
//
// Framing: every message is a 4-byte little-endian length, then that many bytes of UTF-8 JSON.
// A message over max_message_bytes is a protocol error and the connection is closed.
//
// Client -> service
//   {"type":"hello","version":1}                         must be the first message
//   {"type":"subscribe","topics":["readings", ...]}
//   {"type":"unsubscribe","topics":[...]}
//   {"type":"request","id":7,"method":"system_info","params":{}}
// Service -> client
//   {"type":"welcome","version":1,"topics":[...],"methods":[...]}
//   {"type":"event","topic":"readings","seq":42,"data":{...}}
//   {"type":"response","id":7,"ok":true,"data":{...}}
//   {"type":"response","id":7,"ok":false,"error":{"code":"unknown_method","message":"..."}}
//   {"type":"error","error":{"code":"unknown_topic","message":"..."}}   (not tied to a request)
//
// New batches add topics and methods; clients read "welcome" to see what exists.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace pc::ipc {

inline constexpr int protocol_version = 1;
inline constexpr std::size_t max_message_bytes = 1024 * 1024;

// Length prefix + payload.
std::string encode_frame(std::string_view payload);

// Collects bytes as they arrive (in any chunk sizes) and hands out whole messages.
class FrameReader {
public:
    // Returns false (and stays failed) if a frame announces more than max_message_bytes.
    bool feed(const char* data, std::size_t size);
    std::optional<std::string> next();
    bool failed() const { return failed_; }

private:
    std::string buffer_;
    std::size_t offset_ = 0;
    bool failed_ = false;
};

enum class ClientMessageType { hello, subscribe, unsubscribe, request };

struct ClientMessage {
    ClientMessageType type{};
    int version = 0;                   // hello
    std::vector<std::string> topics;   // subscribe / unsubscribe
    std::int64_t id = 0;               // request
    std::string method;                // request
    nlohmann::json params = nlohmann::json::object();
};

struct ParseError {
    std::string code;     // "bad_json", "bad_message"
    std::string message;
};

// Parses one client message. On failure returns nullopt and fills `error`.
std::optional<ClientMessage> parse_client_message(std::string_view text, ParseError& error);

std::string welcome_message(const std::vector<std::string>& topics,
                            const std::vector<std::string>& methods);
std::string event_message(std::string_view topic, std::uint64_t seq, const nlohmann::json& data);
std::string response_ok(std::int64_t id, const nlohmann::json& data);
std::string response_error(std::int64_t id, std::string_view code, std::string_view message);
std::string error_message(std::string_view code, std::string_view message);

}  // namespace pc::ipc
