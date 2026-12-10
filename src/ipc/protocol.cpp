#include "ipc/protocol.h"

#include <cstring>

namespace pc::ipc {

using nlohmann::json;

namespace {

// Invalid UTF-8 (say, an odd process name) becomes U+FFFD instead of throwing.
std::string to_text(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

}  // namespace

std::string encode_frame(std::string_view payload) {
    const auto n = static_cast<std::uint32_t>(payload.size());
    std::string out;
    out.reserve(4 + payload.size());
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<char>((n >> (8 * i)) & 0xFF));  // little-endian
    }
    out.append(payload);
    return out;
}

bool FrameReader::feed(const char* data, std::size_t size) {
    if (failed_) {
        return false;
    }
    // Drop bytes already handed out before growing the buffer, so it never holds more than
    // one partial message plus what just arrived.
    if (offset_ > 0) {
        buffer_.erase(0, offset_);
        offset_ = 0;
    }
    buffer_.append(data, size);
    return true;
}

std::optional<std::string> FrameReader::next() {
    if (failed_ || buffer_.size() - offset_ < 4) {
        return std::nullopt;
    }
    const auto* p = reinterpret_cast<const unsigned char*>(buffer_.data() + offset_);
    const std::uint32_t n = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                            (static_cast<std::uint32_t>(p[2]) << 16) |
                            (static_cast<std::uint32_t>(p[3]) << 24);
    if (n > max_message_bytes) {
        failed_ = true;  // a bad or hostile length: never allocate for it
        buffer_.clear();
        offset_ = 0;
        return std::nullopt;
    }
    if (buffer_.size() - offset_ - 4 < n) {
        return std::nullopt;  // the rest hasn't arrived yet
    }
    std::string message = buffer_.substr(offset_ + 4, n);
    offset_ += 4 + n;
    return message;
}

namespace {

bool read_topics(const json& j, std::vector<std::string>& out) {
    const auto it = j.find("topics");
    if (it == j.end() || !it->is_array()) {
        return false;
    }
    for (const auto& t : *it) {
        if (!t.is_string()) {
            return false;
        }
        out.push_back(t.get<std::string>());
    }
    return true;
}

}  // namespace

std::optional<ClientMessage> parse_client_message(std::string_view text, ParseError& error) {
    const json j = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) {
        error = {"bad_json", "message is not valid JSON"};
        return std::nullopt;
    }
    if (!j.is_object() || !j.contains("type") || !j["type"].is_string()) {
        error = {"bad_message", "message needs a string \"type\""};
        return std::nullopt;
    }
    const std::string type = j["type"].get<std::string>();
    ClientMessage m;
    if (type == "hello") {
        m.type = ClientMessageType::hello;
        if (!j.contains("version") || !j["version"].is_number_integer()) {
            error = {"bad_message", "hello needs an integer \"version\""};
            return std::nullopt;
        }
        m.version = j["version"].get<int>();
    } else if (type == "subscribe" || type == "unsubscribe") {
        m.type = type == "subscribe" ? ClientMessageType::subscribe : ClientMessageType::unsubscribe;
        if (!read_topics(j, m.topics)) {
            error = {"bad_message", type + " needs \"topics\": a list of strings"};
            return std::nullopt;
        }
    } else if (type == "request") {
        m.type = ClientMessageType::request;
        if (!j.contains("id") || !j["id"].is_number_integer() || !j.contains("method") ||
            !j["method"].is_string()) {
            error = {"bad_message", "request needs an integer \"id\" and a string \"method\""};
            return std::nullopt;
        }
        m.id = j["id"].get<std::int64_t>();
        m.method = j["method"].get<std::string>();
        if (j.contains("params")) {
            m.params = j["params"];
        }
    } else {
        error = {"bad_message", "unknown message type \"" + type + "\""};
        return std::nullopt;
    }
    return m;
}

std::string welcome_message(const std::vector<std::string>& topics,
                            const std::vector<std::string>& methods) {
    return to_text(json{{"type", "welcome"},
                        {"version", protocol_version},
                        {"topics", topics},
                        {"methods", methods}});
}

std::string event_message(std::string_view topic, std::uint64_t seq, const json& data) {
    return to_text(json{{"type", "event"}, {"topic", topic}, {"seq", seq}, {"data", data}});
}

std::string response_ok(std::int64_t id, const json& data) {
    return to_text(json{{"type", "response"}, {"id", id}, {"ok", true}, {"data", data}});
}

std::string response_error(std::int64_t id, std::string_view code, std::string_view message) {
    return to_text(json{{"type", "response"},
                        {"id", id},
                        {"ok", false},
                        {"error", {{"code", code}, {"message", message}}}});
}

std::string error_message(std::string_view code, std::string_view message) {
    return to_text(json{{"type", "error"}, {"error", {{"code", code}, {"message", message}}}});
}

}  // namespace pc::ipc
