#include "core/srum_energy.h"

#include <gtest/gtest.h>

#include <sstream>

namespace {

using nlohmann::json;

// Two made-up local days split at Unix second 1'000'000 (the parser takes the calendar as input).
pc::NetworkDay calendar(std::int64_t at) {
    if (at < 1'000'000) return {20270101, 202701, 913'600, 1'000'000};
    return {20270102, 202701, 1'000'000, 1'086'400};
}

constexpr auto header =
    "AppId, UserId, TimeStamp, OnBattery, ScreenOn, TimeInMSec, EnergyLoss, TotalEnergyConsumption\n";

pc::SrumEnergyOptions options() {
    pc::SrumEnergyOptions result;
    result.user_sid = "S-1-5-21-1-2-3-1001";
    result.now = 1'050'000;
    result.days = 2;
    result.calendar = calendar;
    return result;
}

TEST(SrumEnergy, ParsesTheUtcTimestampPowercfgWrites) {
    EXPECT_EQ(pc::parse_srum_time("1970-01-01T00:00:00.0000"), 0);
    EXPECT_EQ(pc::parse_srum_time("2026-12-04T16:03:44.0000"), 1796400224);
    EXPECT_EQ(pc::parse_srum_time("2026-12-04T16:03:44"), 1796400224);
    EXPECT_FALSE(pc::parse_srum_time("2026-13-04T16:03:44.0000"));
    EXPECT_FALSE(pc::parse_srum_time("04/12/2026 16:03"));
    EXPECT_FALSE(pc::parse_srum_time(""));
}

TEST(SrumEnergy, GivesTheUsersAppsAShareOfOnBatteryEnergyPerDay) {
    // 1'036'800 = 1970-01-13T00:00:00 UTC, on the second made-up day.
    std::stringstream csv;
    csv << header
        << "\\Device\\HarddiskVolume3\\Apps\\Editor.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, TRUE, TRUE, 60000, 0, 600\n"
        << "\\Device\\HarddiskVolume3\\Apps\\Editor.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:01:00.0000, TRUE, TRUE, 60000, 0, 150\n"
        << "Example.Package_abc!App, S-1-5-21-1-2-3-1001, 1970-01-13T00:01:00.0000, TRUE, FALSE, 60000, 0, 50\n"
        << "\\Device\\HarddiskVolume3\\Windows\\System32\\svchost.exe, S-1-5-18, 1970-01-13T00:01:00.0000, TRUE, TRUE, 60000, 0, 200\n"
        // Plugged in: ignored. Another account's app: counts toward the total only.
        << "\\Device\\HarddiskVolume3\\Apps\\Editor.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:02:00.0000, FALSE, TRUE, 60000, 0, 9999\n"
        << "\\Device\\HarddiskVolume3\\Apps\\Other.exe, S-1-5-21-1-2-3-1002, 1970-01-13T00:02:00.0000, TRUE, TRUE, 60000, 0, 0\n"
        // The first made-up day.
        << "\\Device\\HarddiskVolume3\\Apps\\Editor.exe, S-1-5-21-1-2-3-1001, 1970-01-12T00:00:00.0000, TRUE, TRUE, 60000, 0, 10\n";
    const auto result = pc::summarize_srum_energy(csv, options());
    ASSERT_EQ(result["state"], "ok") << result.dump();
    EXPECT_EQ(result["unit"], "share_of_on_battery_energy");
    EXPECT_FALSE(result["partial"].get<bool>());
    ASSERT_EQ(result["days"].size(), 2u);
    const auto& today = result["days"][0];
    EXPECT_EQ(today["day"], 20270102);
    ASSERT_EQ(today["apps"].size(), 2u);
    EXPECT_EQ(today["apps"][0]["name"], "Editor.exe");
    EXPECT_DOUBLE_EQ(today["apps"][0]["share_percent"].get<double>(), 75.0);  // 750 of 1000
    EXPECT_EQ(today["apps"][1]["name"], "Example.Package_abc!App");
    EXPECT_DOUBLE_EQ(today["apps"][1]["share_percent"].get<double>(), 5.0);
    EXPECT_DOUBLE_EQ(today["other_apps_share_percent"].get<double>(), 0.0);
    EXPECT_DOUBLE_EQ(today["windows_and_other_accounts_share_percent"].get<double>(), 20.0);
    EXPECT_EQ(result["days"][1]["day"], 20270101);
    EXPECT_DOUBLE_EQ(result["days"][1]["apps"][0]["share_percent"].get<double>(), 100.0);
}

TEST(SrumEnergy, FoldsSmallAppsIntoOtherAppsAndDropsOldOrFutureRows) {
    auto settings = options();
    settings.apps_per_day = 1;
    settings.days = 1;
    std::stringstream csv;
    csv << header
        << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, TRUE, TRUE, 1, 0, 30\n"
        << "B.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, TRUE, TRUE, 1, 0, 10\n"
        << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-12T00:00:00.0000, TRUE, TRUE, 1, 0, 500\n"   // yesterday
        << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-14T00:00:00.0000, TRUE, TRUE, 1, 0, 500\n";  // future
    const auto result = pc::summarize_srum_energy(csv, settings);
    ASSERT_EQ(result["days"].size(), 1u);
    const auto& today = result["days"][0];
    ASSERT_EQ(today["apps"].size(), 1u);
    EXPECT_EQ(today["apps"][0]["name"], "A.exe");
    EXPECT_DOUBLE_EQ(today["apps"][0]["share_percent"].get<double>(), 75.0);
    EXPECT_DOUBLE_EQ(today["other_apps_share_percent"].get<double>(), 25.0);
}

TEST(SrumEnergy, ReportsAnUnknownFormatOrNoBatteryRowsInsteadOfGuessing) {
    std::stringstream wrong("Application, Energy\nA.exe, 5\n");
    EXPECT_EQ(pc::summarize_srum_energy(wrong, options())["state"], "unsupported_format");
    std::stringstream empty;
    EXPECT_EQ(pc::summarize_srum_energy(empty, options())["state"], "unsupported_format");
    std::stringstream plugged_in;
    plugged_in << header << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, FALSE, TRUE, 1, 0, 30\n";
    EXPECT_EQ(pc::summarize_srum_energy(plugged_in, options())["state"], "no_battery_data");
}

TEST(SrumEnergy, SkipsMalformedAndOversizedRowsAndSaysTheResultIsPartial) {
    std::stringstream csv;
    csv << header
        << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, TRUE, TRUE, 1, 0, 30\n"
        << "A.exe, S-1-5-21-1-2-3-1001, not-a-time, TRUE, TRUE, 1, 0, 30\n"
        << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, TRUE, TRUE, 1, 0, -4\n"
        << "A.exe, S-1-5-21-1-2-3-1001, 1970-01-13T00:00:00.0000, TRUE\n"
        << std::string(pc::srum_energy_max_line + 1, 'x') << "\n";
    const auto result = pc::summarize_srum_energy(csv, options());
    ASSERT_EQ(result["state"], "ok");
    EXPECT_TRUE(result["partial"].get<bool>());
    EXPECT_DOUBLE_EQ(result["days"][0]["apps"][0]["share_percent"].get<double>(), 100.0);
}

}  // namespace
