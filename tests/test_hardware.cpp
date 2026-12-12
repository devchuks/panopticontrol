#include "core/hardware.h"
#include "ipc/hardware_payload.h"
#include "ipc/hub.h"

#ifdef _WIN32
#include "platform/sensor_helper_win.h"
#endif

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>

namespace pc {
namespace {

TEST(BatteryHardware, UsesSignedWattsAndCapacityRatio) {
    BatteryReading reading;
    const BatteryPack packs[]{{false, 80'000, 70'000, 30'000, -18'000},
                             {false, 20'000, 18'000, 10'000, 4'000}};
    add_battery_pack_readings(reading, packs);
    EXPECT_EQ(reading.present, true);
    EXPECT_EQ(reading.design_wh, 100);
    EXPECT_EQ(reading.full_charge_wh, 88);
    EXPECT_EQ(reading.remaining_wh, 40);
    EXPECT_EQ(reading.rate_w, -14);
    ASSERT_TRUE(reading.wear_percent);
    EXPECT_NEAR(*reading.wear_percent, 12, 0.001);
}

TEST(BatteryHardware, KeepsRelativeUnitsAndSentinelsOutOfAbsoluteValues) {
    BatteryReading reading;
    const BatteryPack relative{true, 100, 80, 50, 0};
    add_battery_pack_readings(reading, std::span(&relative, 1));
    EXPECT_FALSE(reading.design_wh);
    EXPECT_FALSE(reading.rate_w);
    ASSERT_TRUE(reading.wear_percent);
    EXPECT_NEAR(*reading.wear_percent, 20, 0.001);

    reading = {};
    const BatteryPack unknown{false, UINT32_MAX, 0, UINT32_MAX, INT32_MIN};
    add_battery_pack_readings(reading, std::span(&unknown, 1));
    EXPECT_FALSE(reading.wear_percent);
    EXPECT_FALSE(reading.rate_w);
}

TEST(BatteryHardware, HistoryCountsKnownZeroSeparatelyFromUnknown) {
    BatteryHistorySampler history;
    BatteryReading reading;
    reading.charging = false;
    reading.rate_w = -20;
    EXPECT_FALSE(history.add(119, reading));
    EXPECT_FALSE(history.add(119, {}));
    const auto previous = history.add(120, {});
    ASSERT_TRUE(previous);
    EXPECT_EQ(previous->start, 60);
    const auto rate = previous->metrics[metric_index(Metric::battery_rate_w)];
    EXPECT_EQ(rate.count, 1);
    EXPECT_EQ(rate.sum, -20);
    const auto charging = previous->metrics[metric_index(Metric::battery_charging_fraction)];
    EXPECT_EQ(charging.count, 1);
    EXPECT_EQ(charging.sum, 0);
}

TEST(NvmeHardware, DecodesProtocolCountersWithoutWrapping) {
    std::array<std::uint8_t, 512> page{};
    page[0] = 4;
    page[1] = 44;
    page[2] = 1;
    page[3] = 93;
    page[5] = 110;
    page[48] = 2;
    page[144] = 7;
    ASSERT_FALSE(decode_nvme_health(std::span(page).first(511)));
    std::array<std::uint8_t, 512> empty{};
    empty[3] = 0;  // an all-zero page would otherwise read as "0% spare"
    EXPECT_FALSE(decode_nvme_health(empty));
    auto health = decode_nvme_health(page);
    ASSERT_TRUE(health);
    ASSERT_TRUE(health->temperature_c);
    EXPECT_NEAR(*health->temperature_c, 26.85, 0.001);
    EXPECT_EQ(health->available_spare_percent, 93u);
    EXPECT_EQ(health->percentage_used, 110u);
    EXPECT_EQ(health->critical_warning, 4u);
    EXPECT_EQ(health->host_written_bytes, 1'024'000ull);
    EXPECT_EQ(health->unsafe_shutdowns, 7ull);
    page[63] = 1;
    page[151] = 128;
    health = decode_nvme_health(page);
    ASSERT_TRUE(health);
    EXPECT_FALSE(health->host_written_bytes);
    EXPECT_EQ(health->unsafe_shutdowns, (1ull << 63) + 7);
}

TEST(HardwarePayload, DistinguishesMissingFromZeroAndKeepsLargeCountersExact) {
    HardwareSnapshot snapshot;
    auto json = ipc::hardware_to_json(snapshot);
    EXPECT_TRUE(json["nvme_drives"].is_null());
    EXPECT_TRUE(json["battery"]["rate_w"].is_null());
    EXPECT_TRUE(json["windows_power_plan"].is_null());
    snapshot.battery.rate_w = 0;
    snapshot.windows_power_plan = WindowsPowerPlan{"test-plan-id", "Balanced"};
    snapshot.nvme_drives = std::vector<NvmeDrive>{
        {0, "NVMe test drive", NvmeHealth{{}, {}, 0, 0, UINT64_MAX, 0}},
        {1, {}, {}}};
    json = ipc::hardware_to_json(snapshot);
    EXPECT_EQ(json["battery"]["rate_w"], 0);
    EXPECT_EQ(json["windows_power_plan"]["name"], "Balanced");
    EXPECT_TRUE(json["lenovo"]["power_mode"].is_null());
    EXPECT_EQ(json["nvme_drives"][0]["health"]["host_written_bytes"], "18446744073709551615");
    EXPECT_TRUE(json["nvme_drives"][1]["health"].is_null());
}

TEST(SensorHistory, KeepsLowestAndHighestPerMinuteAndCapsSeries) {
    SensorHistorySampler sampler;
    const SensorSample first[]{{"/cpu/t", 50}, {"/gpu/t", 40}, {"/bad", std::nan("")}};
    const SensorSample spike[]{{"/cpu/t", 90}};
    const SensorSample low[]{{"/cpu/t", 45}};
    EXPECT_FALSE(sampler.add(61, first));
    EXPECT_FALSE(sampler.add(70, spike));
    EXPECT_FALSE(sampler.add(119, low));
    const auto minute = sampler.add(120, low);
    ASSERT_TRUE(minute);
    EXPECT_EQ(minute->start, 60);
    EXPECT_FALSE(minute->series.contains("/bad"));
    const auto& cpu = minute->series.at("/cpu/t");
    EXPECT_EQ(cpu.count, 3);
    EXPECT_DOUBLE_EQ(cpu.sum, 185);
    EXPECT_DOUBLE_EQ(cpu.min, 45);
    EXPECT_DOUBLE_EQ(cpu.max, 90);
    EXPECT_EQ(minute->series.at("/gpu/t").count, 1);

    std::vector<SensorSample> many;
    for (std::size_t i = 0; i < SensorHistorySampler::max_series + 5; ++i) {
        many.push_back({"/s/" + std::to_string(i), 1});
    }
    sampler.add(180, many);
    const auto capped = sampler.flush();
    ASSERT_TRUE(capped);
    EXPECT_EQ(capped->series.size(), SensorHistorySampler::max_series);
    EXPECT_FALSE(sampler.flush());
}

TEST(SensorHistory, TakesTemperaturesAndNvidiaLimitsFromAHelperSample) {
    const auto sample = nlohmann::json::parse(R"({"sampled_at":5,"library_available":true,
        "readings":[
          {"id":"/amdcpu/0/temperature/2","unit":"celsius","value":61.5},
          {"id":"/amdcpu/0/temperature/0","unit":"celsius","value":0},
          {"id":"/amdcpu/0/clock/1","unit":"mhz","value":4800}],
        "nvidia_clock_events":[{"device_index":0,"thermal_throttling":true,"power_capped":false}],
        "lenovo_power_mode":null})");
    const auto samples = ipc::sensor_samples(sample);
    ASSERT_EQ(samples.size(), 3u);
    EXPECT_EQ(samples[0].series, "/amdcpu/0/temperature/2");
    EXPECT_DOUBLE_EQ(samples[0].value, 61.5);
    EXPECT_EQ(samples[1].series, "/nvidia/0/throttle/thermal");
    EXPECT_DOUBLE_EQ(samples[1].value, 1);
    EXPECT_EQ(samples[2].series, "/nvidia/0/throttle/power");
    EXPECT_DOUBLE_EQ(samples[2].value, 0);

    const std::vector<NvmeDrive> drives{{1, "a", NvmeHealth{38.5, {}, 0, 0, {}, {}}}, {2, "b", {}}};
    const auto nvme = ipc::nvme_samples(drives);
    ASSERT_EQ(nvme.size(), 1u);
    EXPECT_EQ(nvme[0].series, "/nvme/1/temperature");
}

struct SensorHistoryPayload : testing::Test {
    std::filesystem::path path() const {
        const auto* info = testing::UnitTest::GetInstance()->current_test_info();
        return std::filesystem::path(PANOPTICONTROL_TEST_DATA_DIR) / info->name() / "history.sqlite3";
    }
    void SetUp() override {
        std::filesystem::remove_all(path().parent_path());
        std::filesystem::create_directories(path().parent_path());
    }
};

TEST_F(SensorHistoryPayload, PicksBucketsForTheRangeAndFiltersSeries) {
    HistoryStore store(path());
    constexpr std::int64_t now = 100 * 86400;
    SensorMinute minute{now - 120, {}};
    minute.series["/cpu/t"] = {120, 2, 55, 65};
    minute.series["/nvidia/0/throttle/thermal"] = {1, 2, 0, 1};
    store.append_sensors(minute);

    auto json = ipc::sensor_history_to_json(store, nlohmann::json::object(), now);
    EXPECT_EQ(json["range_seconds"], 3600);
    EXPECT_EQ(json["bucket_seconds"], 60);
    ASSERT_EQ(json["series"].size(), 2u);
    EXPECT_EQ(json["series"][0]["id"], "/cpu/t");
    EXPECT_EQ(json["series"][0]["kind"], "temperature");
    EXPECT_EQ(json["series"][0]["points"][0]["start"], now - 120);
    EXPECT_EQ(json["series"][0]["points"][0]["max"], 65);
    EXPECT_EQ(json["series"][0]["points"][0]["average"], 60);
    EXPECT_EQ(json["series"][1]["kind"], "throttle");
    EXPECT_EQ(json["series"][1]["points"][0]["max"], 1);
    EXPECT_EQ(json["series"][1]["points"][0]["average"], 0.5);

    json = ipc::sensor_history_to_json(store, {{"range_seconds", 86400}, {"series", {"/cpu/t"}}}, now);
    EXPECT_EQ(json["bucket_seconds"], 240);
    ASSERT_EQ(json["series"].size(), 1u);
    json = ipc::sensor_history_to_json(store, {{"range_seconds", 30 * 86400}}, now);
    EXPECT_EQ(json["bucket_seconds"], 7200);
    json = ipc::sensor_history_to_json(store, {{"range_seconds", 600}, {"max_points", 720}}, now);
    EXPECT_EQ(json["bucket_seconds"], 60);

    for (const auto& bad : {nlohmann::json{{"range_seconds", 59}}, nlohmann::json{{"range_seconds", 31 * 86400}},
                            nlohmann::json{{"max_points", 5}}, nlohmann::json{{"series", "/cpu/t"}},
                            nlohmann::json{{"series", {1}}}}) {
        EXPECT_THROW(ipc::sensor_history_to_json(store, bad, now), ipc::RequestError) << bad.dump();
    }
}

#ifdef _WIN32
TEST(SensorHelperPayload, RejectsMalformedOrOversizedMessages) {
    const std::string valid = R"({"sampled_at":5,"library_available":true,"readings":[
        {"id":"/cpu/temp/0","device_id":"/cpu","device_name":"cpu","device_kind":"Cpu",
         "name":"Package","unit":"celsius","value":42}],"nvidia_clock_events":null,"lenovo_power_mode":null})";
    EXPECT_TRUE(platform::parse_sensor_sample(valid));
    EXPECT_FALSE(platform::parse_sensor_sample(R"({"readings":[]})"));
    EXPECT_FALSE(platform::parse_sensor_sample(valid.substr(0, valid.size() - 1)));
    EXPECT_FALSE(platform::parse_sensor_sample(valid + std::string(48 * 1024, ' ')));
    auto invalid = nlohmann::json::parse(valid);
    invalid["readings"][0]["value"] = "42";
    EXPECT_FALSE(platform::parse_sensor_sample(invalid.dump()));
    for (const auto* state : {"not_installed", "needs_admin", "ready"}) {
        auto with_driver = nlohmann::json::parse(valid);
        with_driver["cpu_driver"] = state;
        EXPECT_TRUE(platform::parse_sensor_sample(with_driver.dump())) << state;
    }
    auto unknown_driver = nlohmann::json::parse(valid);
    unknown_driver["cpu_driver"] = "winring0";
    EXPECT_FALSE(platform::parse_sensor_sample(unknown_driver.dump()));
}

TEST(SensorHelperPayload, AcceptsOnlyKnownFanStates) {
    const auto valid = nlohmann::json::parse(R"({"sampled_at":5,"library_available":true,"readings":[],
        "nvidia_clock_events":null,"lenovo_power_mode":null})");
    // An older helper sends no fan_state at all; a newer one sends null until its first read.
    EXPECT_TRUE(platform::parse_sensor_sample(valid.dump()));
    for (const nlohmann::json state : {nlohmann::json(nullptr), nlohmann::json("ready"),
                                       nlohmann::json("access_denied"), nlohmann::json("unavailable")}) {
        auto with_state = valid;
        with_state["fan_state"] = state;
        EXPECT_TRUE(platform::parse_sensor_sample(with_state.dump())) << state.dump();
    }
    for (const nlohmann::json state : {nlohmann::json("needs_admin"), nlohmann::json(1)}) {
        auto with_state = valid;
        with_state["fan_state"] = state;
        EXPECT_FALSE(platform::parse_sensor_sample(with_state.dump())) << state.dump();
    }
}

TEST(SensorHelperPayload, LenovoFanRowsPassThroughWithZeroRpmAndTheReadingCap) {
    auto sample = nlohmann::json::parse(R"({"sampled_at":5,"library_available":true,"readings":[
        {"id":"/lenovo/fan/1","device_id":"/lenovo","device_kind":"Motherboard","device_name":"Lenovo",
         "name":"Fan 1","unit":"rpm","value":2400},
        {"id":"/lenovo/fan/2","device_id":"/lenovo","device_kind":"Motherboard","device_name":"Lenovo",
         "name":"Fan 2","unit":"rpm","value":0}],
        "nvidia_clock_events":null,"lenovo_power_mode":null,"fan_state":"ready"})");
    const auto parsed = platform::parse_sensor_sample(sample.dump());
    ASSERT_TRUE(parsed);
    const auto json = ipc::hardware_to_json(HardwareSnapshot{}, parsed);
    EXPECT_EQ(json["sensors"]["fan_state"], "ready");
    ASSERT_EQ(json["sensors"]["readings"].size(), 2u);
    EXPECT_EQ(json["sensors"]["readings"][0]["unit"], "rpm");
    EXPECT_EQ(json["sensors"]["readings"][0]["value"], 2400);
    // A stopped fan is a real reading, not a missing one.
    EXPECT_EQ(json["sensors"]["readings"][1]["value"], 0);

    const auto row = sample["readings"][0];
    while (sample["readings"].size() < 128) sample["readings"].push_back(row);
    EXPECT_TRUE(platform::parse_sensor_sample(sample.dump()));
    sample["readings"].push_back(row);
    EXPECT_FALSE(platform::parse_sensor_sample(sample.dump()));
}
#endif

}  // namespace
}  // namespace pc

namespace {

namespace ipc = pc::ipc;

nlohmann::json nvidia_sample(std::int64_t at, bool thermal, bool power, int index = 0) {
    return {{"sampled_at", at}, {"lenovo_power_mode", nullptr},
            {"nvidia_clock_events", nlohmann::json::array({
                {{"device_index", index}, {"device_name", "Fixture GPU"},
                 {"thermal_throttling", thermal}, {"power_capped", power}}})}};
}

TEST(NvidiaLimitDisplay, AlternatingSamplesDoNotFlipTheHeadline) {
    ipc::NvidiaLimitDisplay display;
    for (int at = 10; at < 18; ++at) {
        const bool limited = at % 2 != 0;
        const auto raw = nvidia_sample(at, limited, limited);
        auto card = raw;
        display.apply(card);
        const auto reply = ipc::hardware_to_json({}, card);
        const auto& event = reply["sensors"]["nvidia_clock_events"][0];
        EXPECT_FALSE(event["thermal_throttling"].get<bool>());
        EXPECT_FALSE(event["power_capped"].get<bool>());
        EXPECT_EQ(event["raw_thermal_throttling"], limited);
        EXPECT_EQ(event["raw_power_capped"], limited);
        const auto history = ipc::sensor_samples(raw);
        ASSERT_EQ(history.size(), 2u);
        EXPECT_DOUBLE_EQ(history[0].value, limited ? 1.0 : 0.0);
        EXPECT_DOUBLE_EQ(history[1].value, limited ? 1.0 : 0.0);
    }
}

TEST(NvidiaLimitDisplay, RequiresDistinctSamplesToEnterAndClearEachLimit) {
    ipc::NvidiaLimitDisplay display;
    auto power = [&](std::int64_t at, bool limited) {
        auto card = nvidia_sample(at, false, limited);
        display.apply(card);
        return card["nvidia_clock_events"][0]["power_capped"].get<bool>();
    };
    EXPECT_FALSE(power(10, true));
    EXPECT_FALSE(power(10, true));
    EXPECT_TRUE(power(11, true));
    EXPECT_TRUE(power(12, false));
    EXPECT_TRUE(power(12, false));
    EXPECT_FALSE(power(13, false));
}

TEST(NvidiaLimitDisplay, MissingSamplesDoNotConfirmAChange) {
    ipc::NvidiaLimitDisplay display;
    auto first = nvidia_sample(10, true, false);
    display.apply(first);
    auto missing = nvidia_sample(11, false, false);
    missing["nvidia_clock_events"] = nullptr;
    display.apply(missing);
    EXPECT_TRUE(missing["nvidia_clock_events"].is_null());
    auto next = nvidia_sample(12, true, false);
    display.apply(next);
    const auto& event = next["nvidia_clock_events"][0];
    EXPECT_FALSE(event["thermal_throttling"].get<bool>());
}

}  // namespace
