#include "ipc/hub.h"

#include <gtest/gtest.h>

namespace {

using namespace pc::ipc;
using nlohmann::json;

Hub make_hub(std::size_t max_queued = 32) {
    return Hub({"readings", "status"}, {"echo", "fail"},
               [](const std::string& method, const json& params) -> json {
                   if (method == "fail") {
                       throw RequestError{"broken", "it failed"};
                   }
                   return params;
               },
               max_queued);
}

json next(Hub& hub, ClientId id) {
    auto m = hub.next_outgoing(id);
    return m ? json::parse(*m) : json();
}

void greet(Hub& hub, ClientId id) {
    hub.on_message(id, R"({"type":"hello","version":1})");
    ASSERT_EQ(next(hub, id)["type"], "welcome");
}

TEST(Hub, WelcomeListsTopicsAndMethods) {
    Hub hub = make_hub();
    hub.add_client(1);
    hub.on_message(1, R"({"type":"hello","version":1})");
    const json w = next(hub, 1);
    EXPECT_EQ(w["topics"], json({"readings", "status"}));
    EXPECT_EQ(w["methods"], json({"echo", "fail"}));
    EXPECT_FALSE(hub.should_disconnect(1));
}

TEST(Hub, FirstMessageMustBeHello) {
    Hub hub = make_hub();
    hub.add_client(1);
    hub.on_message(1, R"({"type":"subscribe","topics":["readings"]})");
    EXPECT_EQ(next(hub, 1)["error"]["code"], "hello_required");
    EXPECT_TRUE(hub.should_disconnect(1));
}

TEST(Hub, WrongVersionIsRefused) {
    Hub hub = make_hub();
    hub.add_client(1);
    hub.on_message(1, R"({"type":"hello","version":99})");
    EXPECT_EQ(next(hub, 1)["error"]["code"], "unsupported_version");
    EXPECT_TRUE(hub.should_disconnect(1));
}

TEST(Hub, MalformedInputDisconnects) {
    Hub hub = make_hub();
    hub.add_client(1);
    greet(hub, 1);
    hub.on_message(1, "{oops");
    EXPECT_EQ(next(hub, 1)["error"]["code"], "bad_json");
    EXPECT_TRUE(hub.should_disconnect(1));
}

TEST(Hub, OnlySubscribersGetEvents) {
    Hub hub = make_hub();
    hub.add_client(1);
    hub.add_client(2);
    greet(hub, 1);
    greet(hub, 2);
    EXPECT_FALSE(hub.has_subscribers("readings"));
    hub.on_message(1, R"({"type":"subscribe","topics":["readings"]})");
    EXPECT_TRUE(hub.has_subscribers("readings"));
    hub.publish("readings", {{"cpu_percent", 3.0}});
    const json ev = next(hub, 1);
    EXPECT_EQ(ev["topic"], "readings");
    EXPECT_EQ(ev["data"]["cpu_percent"], 3.0);
    EXPECT_FALSE(hub.has_outgoing(2));
}

TEST(Hub, SlowClientGetsLatestValueNotBacklog) {
    Hub hub = make_hub();
    hub.add_client(1);
    greet(hub, 1);
    hub.on_message(1, R"({"type":"subscribe","topics":["readings","status"]})");
    hub.publish("readings", {{"n", 1}});
    hub.publish("status", {{"n", 10}});
    for (int i = 2; i <= 100; ++i) {
        hub.publish("readings", {{"n", i}});
    }
    // One event per topic, newest data, original order between topics.
    const json a = next(hub, 1);
    const json b = next(hub, 1);
    EXPECT_EQ(a["topic"], "readings");
    EXPECT_EQ(a["data"]["n"], 100);
    EXPECT_EQ(a["seq"], 100);  // seq shows the client how many it skipped
    EXPECT_EQ(b["topic"], "status");
    EXPECT_FALSE(hub.has_outgoing(1));
}

TEST(Hub, UnsubscribeStopsEventsAndDropsWaitingOne) {
    Hub hub = make_hub();
    hub.add_client(1);
    greet(hub, 1);
    hub.on_message(1, R"({"type":"subscribe","topics":["readings"]})");
    hub.publish("readings", {{"n", 1}});
    hub.on_message(1, R"({"type":"unsubscribe","topics":["readings"]})");
    EXPECT_FALSE(hub.has_outgoing(1));
    hub.publish("readings", {{"n", 2}});
    EXPECT_FALSE(hub.has_outgoing(1));
}

TEST(Hub, UnknownTopicIsAnErrorButNotFatal) {
    Hub hub = make_hub();
    hub.add_client(1);
    greet(hub, 1);
    hub.on_message(1, R"({"type":"subscribe","topics":["nope","readings"]})");
    EXPECT_EQ(next(hub, 1)["error"]["code"], "unknown_topic");
    EXPECT_FALSE(hub.should_disconnect(1));
    EXPECT_TRUE(hub.has_subscribers("readings"));
}

TEST(Hub, RequestsGetResponsesWithTheirId) {
    Hub hub = make_hub();
    hub.add_client(1);
    greet(hub, 1);
    hub.on_message(1, R"({"type":"request","id":5,"method":"echo","params":{"x":1}})");
    hub.on_message(1, R"({"type":"request","id":6,"method":"fail"})");
    hub.on_message(1, R"({"type":"request","id":7,"method":"nope"})");
    const json ok = next(hub, 1);
    EXPECT_EQ(ok["id"], 5);
    EXPECT_EQ(ok["ok"], true);
    EXPECT_EQ(ok["data"]["x"], 1);
    const json failed = next(hub, 1);
    EXPECT_EQ(failed["id"], 6);
    EXPECT_EQ(failed["error"]["code"], "broken");
    EXPECT_EQ(next(hub, 1)["error"]["code"], "unknown_method");
    EXPECT_FALSE(hub.should_disconnect(1));
}

TEST(Hub, ClientThatNeverReadsRepliesIsDisconnected) {
    Hub hub = make_hub(4);
    hub.add_client(1);
    hub.on_message(1, R"({"type":"hello","version":1})");  // welcome = reply 1
    for (int i = 0; i < 4; ++i) {
        hub.on_message(1, R"({"type":"request","id":1,"method":"echo"})");
    }
    EXPECT_TRUE(hub.should_disconnect(1));
}

TEST(Hub, WakeIsCalledWhenSomethingIsQueued) {
    Hub hub = make_hub();
    int wakes = 0;
    hub.set_wake([&] { ++wakes; });
    hub.add_client(1);
    hub.on_message(1, R"({"type":"hello","version":1})");
    EXPECT_EQ(wakes, 1);
    hub.publish("readings", {});  // nobody subscribed: no wake
    EXPECT_EQ(wakes, 1);
}

TEST(Hub, RemovedClientIsForgotten) {
    Hub hub = make_hub();
    hub.add_client(1);
    greet(hub, 1);
    hub.on_message(1, R"({"type":"subscribe","topics":["readings"]})");
    hub.remove_client(1);
    EXPECT_EQ(hub.client_count(), 0u);
    EXPECT_FALSE(hub.has_subscribers("readings"));
    EXPECT_TRUE(hub.should_disconnect(1));
}

}  // namespace
