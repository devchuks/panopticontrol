#include "ipc/health_api.h"
#include "ipc/hub.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>

using namespace pc;
using namespace pc::ipc;
using nlohmann::json;

namespace {

struct HealthApiTest : testing::Test {
    static constexpr std::int64_t now = 1'800'000'000;
    std::filesystem::path dir = std::filesystem::path(PANOPTICONTROL_TEST_DATA_DIR) /
        ("health-api-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    StopSignal stop;
    ThreadPool pool{1, 4};
    std::mutex history_mutex;
    std::unique_ptr<HistoryStore> history;
    std::unique_ptr<SpaceHistory> space;
    std::unique_ptr<HealthApi> api;

    void SetUp() override {
        std::filesystem::create_directories(dir);
        history = std::make_unique<HistoryStore>(dir / "history.sqlite3");
        space = std::make_unique<SpaceHistory>(dir / "space.sqlite3");
        api = std::make_unique<HealthApi>(
            pool, stop, history, history_mutex, space.get(),
            [](std::string_view source, const HealthSourceState&, std::int64_t at) {
                return HealthBatch{std::string(source), "empty", at, std::nullopt, std::nullopt, {}};
            },
            [] { return now; }, [] { return json::object(); }, [](const std::string&) {});
    }
};

}  // namespace

TEST_F(HealthApiTest, MomentOnlyReturnsFileChangesInsideItsTimeWindow) {
    space->add_events({{now, "C:\\fixture\\inside.bin", "new", 20, 20},
                       {now + 600, "C:\\fixture\\outside.bin", "new", 1000, 1000}});
    const auto result = api->handle("timeline_moment", {{"at", now}, {"radius_seconds", 120}});
    const auto& changes = result.at("disk_changes");
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes.at(0).at("path"), "C:\\fixture\\inside.bin");
    EXPECT_TRUE(result.at("metrics").empty());
}

TEST_F(HealthApiTest, RetryBookmarkAndGenerateDefaultPrivateReport) {
    const auto first = api->handle("save_slowdown_bookmark", {{"note", "private fixture"}, {"request_key", "request-1"}});
    const auto retry = api->handle("save_slowdown_bookmark", {{"note", "edited"}, {"request_key", "request-1"}});
    EXPECT_EQ(first.at("id"), retry.at("id"));
    EXPECT_EQ(retry.at("detail"), "private fixture");
    const auto report = api->handle("health_report", json::object());
    EXPECT_FALSE(report.at("include_private").get<bool>());
    EXPECT_EQ(report.at("markdown").get<std::string>().find("private fixture"), std::string::npos);
}

TEST_F(HealthApiTest, BadLimitsAndWrongTypesHaveAProtocolError) {
    EXPECT_THROW(api->handle("timeline", {{"limit", 5000}}), RequestError);
    EXPECT_THROW(api->handle("timeline", {{"kind", false}}), RequestError);
    EXPECT_THROW(api->handle("timeline_moment", json::object()), RequestError);
    EXPECT_THROW(api->handle("health_report", {{"include_private", "yes"}}), RequestError);
}

TEST_F(HealthApiTest, SuccessfulRefreshRetainsTheBackfillGapMarker) {
    history->import_health({"system_events", "partial", now - 60, "initial", json{{"history_gap_possible", true}}, {}});
    history->import_health({"system_events", "ready", now, "latest", std::nullopt, {}});
    const auto sources = api->handle("health_sources", json::object());
    ASSERT_EQ(sources.at(0).at("source"), "system_events");
    EXPECT_EQ(sources.at(0).at("state"), "ready");
    EXPECT_EQ(sources.at(0).at("observed_at"), now);
    EXPECT_EQ(sources.at(0).at("history_gap_possible"), true);
}

TEST_F(HealthApiTest, FailedWinGetScanKeepsTheLastSuccessfulResult) {
    const auto found = api->handle("winget_import", {{"output",
        "Name        Id          Version   Available  Source\n"
        "-----------------------------------------------------\n"
        "Tool Name   Example.Id  1.0       1.1        winget\n"}, {"exit_code", 0}});
    EXPECT_EQ(found.at("state"), "ready");
    const auto failed = api->handle("winget_import", {{"output", "Unreachable"}, {"exit_code", 5}});
    EXPECT_EQ(failed.at("state"), "unavailable");
    const auto updates = api->handle("winget_updates", json::object());
    EXPECT_EQ(updates.at("total"), 1);
    EXPECT_EQ(updates.at("status").at("observed_at"), now);
    EXPECT_EQ(updates.at("items").at(0).at("available"), "1.1");
}
