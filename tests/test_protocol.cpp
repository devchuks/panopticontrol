#include "ipc/protocol.h"

#include <gtest/gtest.h>

namespace {

using namespace pc::ipc;

TEST(Protocol, FrameRoundTripInOneChunk) {
    FrameReader r;
    const std::string bytes = encode_frame("hello") + encode_frame("") + encode_frame("world");
    ASSERT_TRUE(r.feed(bytes.data(), bytes.size()));
    EXPECT_EQ(r.next(), "hello");
    EXPECT_EQ(r.next(), "");
    EXPECT_EQ(r.next(), "world");
    EXPECT_EQ(r.next(), std::nullopt);
}

TEST(Protocol, FrameArrivingOneByteAtATime) {
    FrameReader r;
    const std::string bytes = encode_frame("{\"type\":\"hello\"}");
    for (std::size_t i = 0; i + 1 < bytes.size(); ++i) {
        r.feed(&bytes[i], 1);
        EXPECT_EQ(r.next(), std::nullopt) << "complete too early at byte " << i;
    }
    r.feed(&bytes.back(), 1);
    EXPECT_EQ(r.next(), "{\"type\":\"hello\"}");
}

TEST(Protocol, LengthIsLittleEndian) {
    const std::string f = encode_frame(std::string(258, 'x'));
    EXPECT_EQ(static_cast<unsigned char>(f[0]), 2);
    EXPECT_EQ(static_cast<unsigned char>(f[1]), 1);
    EXPECT_EQ(static_cast<unsigned char>(f[2]), 0);
    EXPECT_EQ(static_cast<unsigned char>(f[3]), 0);
}

TEST(Protocol, OversizedFrameFailsWithoutAllocating) {
    FrameReader r;
    const char huge[4] = {'\xFF', '\xFF', '\xFF', '\x7F'};  // ~2 GB announced
    r.feed(huge, 4);
    EXPECT_EQ(r.next(), std::nullopt);
    EXPECT_TRUE(r.failed());
    EXPECT_FALSE(r.feed("more", 4));
}

TEST(Protocol, LimitIsInclusive) {
    FrameReader r;
    const std::string ok = encode_frame(std::string(max_message_bytes, 'a'));
    r.feed(ok.data(), ok.size());
    EXPECT_EQ(r.next()->size(), max_message_bytes);
    EXPECT_FALSE(r.failed());
}

TEST(Protocol, ParsesEachClientMessage) {
    ParseError e;
    auto hello = parse_client_message(R"({"type":"hello","version":1})", e);
    ASSERT_TRUE(hello);
    EXPECT_EQ(hello->type, ClientMessageType::hello);
    EXPECT_EQ(hello->version, 1);

    auto sub = parse_client_message(R"({"type":"subscribe","topics":["readings","status"]})", e);
    ASSERT_TRUE(sub);
    EXPECT_EQ(sub->topics, (std::vector<std::string>{"readings", "status"}));

    auto req = parse_client_message(R"({"type":"request","id":7,"method":"system_info"})", e);
    ASSERT_TRUE(req);
    EXPECT_EQ(req->id, 7);
    EXPECT_EQ(req->method, "system_info");
    EXPECT_TRUE(req->params.is_object());
}

TEST(Protocol, RejectsBadMessages) {
    ParseError e;
    EXPECT_FALSE(parse_client_message("not json", e));
    EXPECT_EQ(e.code, "bad_json");
    EXPECT_FALSE(parse_client_message("[1,2]", e));
    EXPECT_EQ(e.code, "bad_message");
    EXPECT_FALSE(parse_client_message(R"({"type":"launch_missiles"})", e));
    EXPECT_FALSE(parse_client_message(R"({"type":"hello"})", e));
    EXPECT_FALSE(parse_client_message(R"({"type":"subscribe","topics":"readings"})", e));
    EXPECT_FALSE(parse_client_message(R"({"type":"subscribe","topics":[1]})", e));
    EXPECT_FALSE(parse_client_message(R"({"type":"request","id":"7","method":"x"})", e));
}

TEST(Protocol, ServerMessagesAreValidJson) {
    const auto w = nlohmann::json::parse(welcome_message({"readings"}, {"system_info"}));
    EXPECT_EQ(w["type"], "welcome");
    EXPECT_EQ(w["version"], protocol_version);
    const auto ev = nlohmann::json::parse(event_message("readings", 3, {{"cpu_percent", 1.5}}));
    EXPECT_EQ(ev["seq"], 3);
    EXPECT_EQ(ev["data"]["cpu_percent"], 1.5);
    const auto bad = nlohmann::json::parse(response_error(9, "unknown_method", "no \"x\""));
    EXPECT_EQ(bad["ok"], false);
    EXPECT_EQ(bad["error"]["code"], "unknown_method");
}

}  // namespace
