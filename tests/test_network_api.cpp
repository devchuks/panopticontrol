#include "ipc/network_api.h"

#include "ipc/hub.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>

namespace {

using nlohmann::json;
using pc::ipc::NetworkApi;
using namespace std::chrono_literals;

struct NetworkApiTest : testing::Test {
    const std::filesystem::path folder = std::filesystem::path(PANOPTICONTROL_TEST_DATA_DIR) /
                                         testing::UnitTest::GetInstance()->current_test_info()->name();
    std::mutex history_mutex;
    std::unique_ptr<pc::HistoryStore> history;
    pc::ThreadPool pool{1, 2};
    std::atomic<unsigned> diagnostics{0}, captures{0}, configuration_reads{0};
    std::promise<std::string> first_diagnostic;
    std::promise<void> cancelled;

    void SetUp() override {
        std::filesystem::create_directories(folder);
        std::filesystem::remove(folder / "history.sqlite3");
        std::filesystem::remove(folder / "history.sqlite3-journal");
        history = std::make_unique<pc::HistoryStore>(folder / "history.sqlite3");
    }

    NetworkApi::Sources sources() {
        return {
            [&] {
                ++captures;
                return json{{"state", "ok"}, {"rows", json::array({
                    {{"pid", 1}, {"local_port", 42}},
                    {{"pid", 2}, {"local_port", 43}}
                })}};
            },
            [&] {
                ++configuration_reads;
                return json{{"dns_state", "ok"}, {"dns", {{"adapter", {"192.0.2.1"}}}},
                            {"hosts", {{"state", "ok"}, {"contents", "127.0.0.1 localhost"}}}};
            },
            [&](std::string_view kind, const json&, std::stop_token stop, const NetworkApi::Report& report) {
                if (diagnostics.fetch_add(1) == 0) first_diagnostic.set_value(std::string(kind));
                if (kind == "wifi") return json{{"state", "location_denied"}};
                if (kind == "ping") {
                    report({{"test", true}});
                    std::mutex waiting;
                    std::unique_lock lock(waiting);
                    std::condition_variable_any wake;
                    wake.wait_for(lock, stop, 4s, [] { return false; });
                    if (stop.stop_requested()) cancelled.set_value();
                }
                return json{{"state", "ok"}};
            }
        };
    }
};

TEST_F(NetworkApiTest, PollingIsPassiveAndConnectionReadsAreOnDemand) {
    NetworkApi api(pool, history, history_mutex, sources());
    const auto now = std::chrono::steady_clock::now();
    const auto wall = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::vector<pc::AdapterCounters> adapters{{1, "Wi-Fi", 10, 20, "test"}};
    api.sample(adapters, now, wall, false);
    EXPECT_EQ(captures.load(), 0u);
    EXPECT_EQ(configuration_reads.load(), 1u);
    EXPECT_EQ(diagnostics.load(), 0u);
    ASSERT_EQ(api.handle("network.connections", json::object())["state"], "pending");
    api.sample(adapters, now + 5s, wall + 5, false);
    EXPECT_EQ(captures.load(), 1u);
    EXPECT_EQ(configuration_reads.load(), 1u);
    const auto port = api.handle("network.connections", {{"port", 43}});
    ASSERT_EQ(port["rows"].size(), 1u);
    EXPECT_EQ(port["rows"][0]["pid"], 2);
    EXPECT_EQ(diagnostics.load(), 0u);
}

TEST_F(NetworkApiTest, SpeedTestNeedsSettingAndFreshConsent) {
    NetworkApi api(pool, history, history_mutex, sources());
    EXPECT_THROW(api.handle("network.speed_start", {{"consent", "mlab_public_ip_v1"}}), pc::ipc::RequestError);
    api.handle("network.settings", {{"allow_speed_test", true}});
    EXPECT_THROW(api.handle("network.speed_start", json::object()), pc::ipc::RequestError);
    EXPECT_EQ(diagnostics.load(), 0u);
    auto started = first_diagnostic.get_future();
    const auto response = api.handle("network.speed_start", {{"consent", "mlab_public_ip_v1"}});
    EXPECT_EQ(response["kind"], "speed");
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(started.get(), "speed");
    pool.close();
    EXPECT_EQ(diagnostics.load(), 1u);
}

TEST_F(NetworkApiTest, PingCanBeCancelledWithoutStartingAnotherJob) {
    NetworkApi api(pool, history, history_mutex, sources());
    auto started = first_diagnostic.get_future();
    auto stopped = cancelled.get_future();
    const auto ping = api.handle("network.ping_start", {{"router", true}});
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    EXPECT_THROW(api.handle("network.discovery_start", {{"adapter", "test"}}), pc::ipc::RequestError);
    api.handle("network.cancel", {{"id", ping.at("id")}});
    ASSERT_EQ(stopped.wait_for(2s), std::future_status::ready);
    pool.close();
    EXPECT_EQ(api.handle("network.diagnostic", {{"kind", "ping"}})["state"], "cancelled");
    EXPECT_EQ(diagnostics.load(), 1u);
}

TEST_F(NetworkApiTest, WifiPermissionFailureDoesNotDisableAdapterReads) {
    NetworkApi api(pool, history, history_mutex, sources());
    api.handle("network.wifi_scan", json::object());
    pool.close();
    const auto result = api.handle("network.diagnostic", {{"kind", "wifi"}});
    EXPECT_EQ(result["result"]["state"], "location_denied");
    const std::vector<pc::AdapterCounters> adapters{{1, "Wi-Fi", 100, 200, "test"}};
    const auto now = std::chrono::steady_clock::now();
    api.sample(adapters, now, 100, false);
    EXPECT_EQ(api.rates()["adapters"].size(), 1u);
}

std::int64_t wall_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// Two adapter samples 5 s apart: 300 bytes in and 200 out on one fake adapter.
void transfer_500_bytes(NetworkApi& api) {
    const auto now = std::chrono::steady_clock::now();
    const auto wall = wall_now();
    api.sample(std::vector<pc::AdapterCounters>{{1, "Wi-Fi", 1000, 2000, "test"}}, now, wall, false);
    api.sample(std::vector<pc::AdapterCounters>{{1, "Wi-Fi", 1300, 2200, "test"}}, now + 5s, wall + 5, false);
}

TEST_F(NetworkApiTest, UsageAndSettingsSurviveARestart) {
    {
        NetworkApi api(pool, history, history_mutex, sources());
        api.handle("network.settings", {{"cap_bytes", 1'000'000}, {"cap_adapters", {"test"}}});
        transfer_500_bytes(api);
        api.flush();  // what the service does on a clean stop
    }
    history.reset();
    history = std::make_unique<pc::HistoryStore>(folder / "history.sqlite3");
    NetworkApi restarted(pool, history, history_mutex, sources());
    const auto usage = restarted.handle("network.usage", json::object());
    EXPECT_EQ(usage["state"], "ok");
    EXPECT_EQ(usage["month_received_bytes"], 300);
    EXPECT_EQ(usage["month_sent_bytes"], 200);
    EXPECT_EQ(usage["cap_used_bytes"], 500);
    EXPECT_EQ(usage["cap_bytes"], 1'000'000);
    EXPECT_TRUE(usage["cap_alert"].is_null());
    const auto settings = restarted.handle("network.settings", json::object());
    EXPECT_EQ(settings["cap_adapters"], json::array({"test"}));
    EXPECT_FALSE(settings["allow_speed_test"].get<bool>());
}

TEST_F(NetworkApiTest, MonthlyCapAlertFiresOnceAndIsKeptAcrossARestart) {
    json first_alert;
    {
        NetworkApi api(pool, history, history_mutex, sources());
        api.handle("network.settings", {{"cap_bytes", 400}});
        transfer_500_bytes(api);
        api.flush();
        first_alert = api.handle("network.usage", json::object())["cap_alert"];
        ASSERT_TRUE(first_alert.is_object()) << "500 bytes used against a 400-byte cap";
        EXPECT_EQ(first_alert["used_bytes"], 500);
        EXPECT_EQ(first_alert["cap_bytes"], 400);
        transfer_500_bytes(api);  // more traffic the same month does not raise a second alert
        api.flush();
        EXPECT_EQ(api.handle("network.usage", json::object())["cap_alert"], first_alert);
    }
    history.reset();
    history = std::make_unique<pc::HistoryStore>(folder / "history.sqlite3");
    NetworkApi restarted(pool, history, history_mutex, sources());
    const auto usage = restarted.handle("network.usage", json::object());
    EXPECT_EQ(usage["cap_alert"], first_alert);
    EXPECT_EQ(usage["cap_used_bytes"], 1000);
}

TEST_F(NetworkApiTest, CapAdaptersLimitWhatCountsTowardTheCap) {
    NetworkApi api(pool, history, history_mutex, sources());
    api.handle("network.settings", {{"cap_bytes", 400}, {"cap_adapters", {"some-other-adapter"}}});
    transfer_500_bytes(api);
    api.flush();
    const auto usage = api.handle("network.usage", json::object());
    EXPECT_EQ(usage["cap_used_bytes"], 0);
    EXPECT_TRUE(usage["cap_alert"].is_null());
}

TEST_F(NetworkApiTest, SpeedTestConsentMustBeExactAndIsAskedAgainAfterARestart) {
    {
        NetworkApi api(pool, history, history_mutex, sources());
        api.handle("network.settings", {{"allow_speed_test", true}});
        EXPECT_THROW(api.handle("network.speed_start", {{"consent", true}}), pc::ipc::RequestError);
        EXPECT_THROW(api.handle("network.speed_start", {{"consent", "mlab_public_ip_v0"}}), pc::ipc::RequestError);
        EXPECT_THROW(api.handle("network.speed_start", {{"consent", "yes"}}), pc::ipc::RequestError);
    }
    history.reset();
    history = std::make_unique<pc::HistoryStore>(folder / "history.sqlite3");
    NetworkApi restarted(pool, history, history_mutex, sources());
    // The opt-in setting is remembered, but each test still needs a fresh acknowledgement.
    EXPECT_TRUE(restarted.handle("network.settings", json::object())["allow_speed_test"].get<bool>());
    EXPECT_THROW(restarted.handle("network.speed_start", json::object()), pc::ipc::RequestError);
    pool.close();
    EXPECT_EQ(diagnostics.load(), 0u);
}

}  // namespace
