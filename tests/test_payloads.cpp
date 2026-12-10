#include "ipc/payloads.h"

#include <gtest/gtest.h>

namespace {

using namespace pc;

TEST(Payloads, MissingReadingsAreNullNotZero) {
    Reading r;
    r.cpu_percent = 12.5;
    const auto j = ipc::to_json(r);
    EXPECT_EQ(j["cpu_percent"], 12.5);
    EXPECT_TRUE(j["memory"].is_null());
    EXPECT_TRUE(j["battery_percent"].is_null());
    EXPECT_TRUE(j["adapters"].is_array());
}

TEST(Payloads, ProcessTreeKeepsShape) {
    ProcessPoll poll;
    ProcessRow row;
    row.id = {42, 1000};
    row.name = "app.exe";
    row.cpu_percent = 1.0;
    row.parent = 4;
    row.depth = 1;
    row.signature.status = SignatureStatus::signed_file;
    poll.tree.push_back(row);
    const auto j = ipc::processes_to_json(poll);
    ASSERT_EQ(j["processes"].size(), 1u);
    const auto& p = j["processes"][0];
    EXPECT_EQ(p["pid"], 42);
    EXPECT_EQ(p["started"], 1000);
    EXPECT_EQ(p["depth"], 1);
    EXPECT_EQ(p["signature"], "signed");
    EXPECT_TRUE(p["ram_bytes"].is_null());
    EXPECT_TRUE(p["gpu_percent"].is_null());  // no GPU data given
    EXPECT_TRUE(j["gpus"].is_null());
}

TEST(Payloads, GpuColumnsPerAdapter) {
    ProcessPoll poll;
    ProcessRow busy;
    busy.id = {42, 1};
    ProcessRow idle;
    idle.id = {43, 1};
    poll.tree = {busy, idle};
    ProcessGpuUse gpu{{"GPU A", "GPU B"}, {{42, {12.5, 0.0}}}};
    const auto j = ipc::processes_to_json(poll, &gpu);
    EXPECT_EQ(j["gpus"], nlohmann::json({"GPU A", "GPU B"}));
    EXPECT_EQ(j["processes"][0]["gpu_percent"], nlohmann::json({12.5, 0.0}));
    EXPECT_EQ(j["processes"][1]["gpu_percent"], nlohmann::json({0.0, 0.0}));  // no entry = none used
}

TEST(Payloads, NonAsciiNamesSurvive) {
    SystemInfo info;
    info.cpu = "Ünïcode CPU ™";
    const auto text = ipc::to_json(info).dump();
    EXPECT_EQ(nlohmann::json::parse(text)["cpu"], "Ünïcode CPU ™");
}

}  // namespace
