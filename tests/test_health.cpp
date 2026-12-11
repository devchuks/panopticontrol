#include "core/health.h"
#include "core/winget_list.h"

#include <gtest/gtest.h>

using namespace pc;
using nlohmann::json;

TEST(Health, SnapshotChangesUseObservationTimeAndIgnoreUnchangedPackages) {
    const auto before = json::array({
        {{"id", "keep"}, {"name", "Keep"}, {"version", "1"}},
        {{"id", "update"}, {"name", "Update"}, {"version", "1"}},
        {{"id", "remove"}, {"name", "Remove"}, {"version", "1"}},
    });
    const auto after = json::array({
        {{"id", "keep"}, {"name", "Keep renamed"}, {"version", "1"}},
        {{"id", "update"}, {"name", "Update"}, {"version", "2"}},
        {{"id", "new"}, {"name", "New"}, {"version", "1"}},
    });

    const auto changes = inventory_changes(before, after, "app_change", 500);
    ASSERT_EQ(changes.size(), 3u);
    EXPECT_EQ(changes[0].time, 500);
    EXPECT_EQ(changes[0].facts.at("operation"), "added");
    EXPECT_EQ(changes[1].facts.at("old_version"), "1");
    EXPECT_EQ(changes[1].facts.at("version"), "2");
    EXPECT_EQ(changes[2].facts.at("operation"), "removed");
    EXPECT_TRUE(inventory_changes(nullptr, after, "app_change", 500).empty());
}

TEST(Health, ReportUsesCountsWithoutUntrustedTextByDefault) {
    HealthRecord event;
    event.event = {100, "record", "crash", "Application Error", 1000, "C:\\Users\\Name\\app.exe",
                   "private note and \\\\computer\\share", {{"account", "Name"}}};
    const auto report = health_report({{"crash", 1}}, {event}, false);
    EXPECT_NE(report.find("Application crashes"), std::string::npos);
    EXPECT_NE(report.find("1000"), std::string::npos);
    EXPECT_EQ(report.find("Name"), std::string::npos);
    EXPECT_EQ(report.find("private note"), std::string::npos);
    EXPECT_EQ(report.find("computer"), std::string::npos);
    EXPECT_NE(health_report({{"crash", 1}}, {event}, true).find("app.exe"), std::string::npos);
}

TEST(Health, WinGetOnlyImportsARecognizedListOrAnExplicitEmptyResult) {
    const auto result = read_winget_list(
        "\x1b[2K\rName        Id          Version   Available  Source\n"
        "-----------------------------------------------------\n"
        "Tool Name   Example.Id  1.0       1.1        winget\n"
        "1 upgrade available.\n", 0, 200);
    ASSERT_EQ(result.state, "ready");
    ASSERT_TRUE(result.data);
    EXPECT_EQ(result.data->at(0).at("id"), "Example.Id");
    EXPECT_EQ(read_winget_list("No applicable upgrade found.", 0, 210).state, "empty");
    EXPECT_EQ(read_winget_list("Source unavailable", 0, 210).state, "unavailable");
    EXPECT_EQ(read_winget_list("No applicable upgrade found.", 5, 210).state, "unavailable");
}

TEST(Health, ExplanationsUseProviderAndCodeTogether) {
    EXPECT_FALSE(explain_health_event("Microsoft-Windows-Kernel-Power", 41).empty());
    EXPECT_TRUE(explain_health_event("Unrelated", 41).empty());
}
