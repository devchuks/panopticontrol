#include "ipc/file_index_api.h"
#include "ipc/hub.h"
#include "fakes/mft_builder.h"

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

namespace {

using pc::test::RecordBuilder;
using json = nlohmann::json;

std::unique_ptr<pc::VolumeReader> small_drive() {
    std::vector<std::vector<std::byte>> r(16);
    r[5] = RecordBuilder(5, true).file_name(5, 5, u".").build();
    r[8] = RecordBuilder(1, true).file_name(5, 5, u"Games").build();
    r[9] = RecordBuilder(1).file_name(8, 1, u"big game.pak").nonresident_data(5ull << 30, 5ull << 30).build();
    r[10] = RecordBuilder(1).file_name(8, 1, u"save.dat").nonresident_data(10'000, 12'288).build();
    r[11] = RecordBuilder(1).file_name(5, 5, u"holiday.mp4").nonresident_data(1ull << 30, 1ull << 30).build();
    return std::make_unique<pc::test::FakeVolume>(std::move(r), std::vector<pc::DiskExtent>{{10, 4}});
}

struct Fixture {
    pc::ThreadPool pool{2, 4};
    std::mutex mutex;
    std::vector<json> published;
    pc::ipc::FileIndexApi api{pool, small_drive, {}, [this](const json& j) {
                                  std::lock_guard lock(mutex);
                                  published.push_back(j);
                              }};

    json wait_until_done() {
        for (int i = 0; i < 500; ++i) {
            const auto st = api.status();
            if (st["state"] != "scanning") return st;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return api.status();
    }
};

template <typename F>
std::string error_code(F&& f) {
    try {
        f();
    } catch (const pc::ipc::RequestError& e) {
        return e.code;
    }
    return "none";
}

}  // namespace

TEST(FileIndexApi, ScansOnAWorkerThenAnswersQueries) {
    Fixture f;
    EXPECT_EQ(f.api.status()["state"], "empty");
    EXPECT_EQ(error_code([&] { f.api.handle("search", json::object()); }), "not_ready");

    EXPECT_EQ(f.api.handle("index_start", nullptr)["started"], true);
    const auto st = f.wait_until_done();
    ASSERT_EQ(st["state"], "ready") << st.dump();
    EXPECT_EQ(st["files"], 3);
    {
        std::lock_guard lock(f.mutex);
        ASSERT_GE(f.published.size(), 2u);
        EXPECT_EQ(f.published.front()["state"], "scanning");
        EXPECT_EQ(f.published.back()["state"], "ready");
    }

    auto r = f.api.handle("search", {{"text", "GAME"}});
    EXPECT_EQ(r["total"], 2);
    EXPECT_EQ(r["items"][0]["name"], "big game.pak");
    EXPECT_EQ(r["items"][0]["path"], "C:\\Games\\big game.pak");
    EXPECT_EQ(r["items"][1]["dir"], true);

    r = f.api.handle("search", {{"extension", ".DAT"}, {"inside", "C:\\Games"}});
    EXPECT_EQ(r["total"], 1);

    r = f.api.handle("folder", json::object());
    EXPECT_EQ(r["folder"]["path"], "C:\\");
    EXPECT_TRUE(r["parent"].is_null());
    EXPECT_EQ(r["items"][0]["name"], "Games");
    EXPECT_EQ(r["items"][0]["files"], 2);
    r = f.api.handle("folder", {{"path", "c:\\games"}});
    EXPECT_EQ(r["parent"], "C:\\");
    EXPECT_EQ(r["items"].size(), 2u);

    r = f.api.handle("biggest", {{"limit", 2}});
    EXPECT_EQ(r["items"][0]["name"], "big game.pak");
    EXPECT_EQ(r["items"][1]["name"], "holiday.mp4");

    r = f.api.handle("types", json::object());
    EXPECT_EQ(r["categories"][0]["key"], "Games");
    EXPECT_EQ(r["extensions"][0]["key"], "pak");

    EXPECT_EQ(error_code([&] { f.api.handle("folder", {{"path", "C:\\Nope"}}); }), "not_found");
    EXPECT_EQ(error_code([&] { f.api.handle("search", {{"limit", -3}}); }), "bad_params");
    EXPECT_EQ(error_code([&] { f.api.handle("search", {{"text", 5}}); }), "bad_params");
}

TEST(FileIndexApi, ReportsAFailedScan) {
    pc::ThreadPool pool{1, 2};
    pc::ipc::FileIndexApi api(
        pool,
        [] {
            auto v = small_drive();
            static_cast<pc::test::FakeVolume&>(*v).fail_reads = true;
            return v;
        },
        {}, [](const json&) {});
    api.handle("index_start", nullptr);
    for (int i = 0; i < 500 && api.status()["state"] == "scanning"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto st = api.status();
    EXPECT_EQ(st["state"], "failed");
    EXPECT_NE(st["error"].get<std::string>().find("fake read failed"), std::string::npos);
}

TEST(FileIndexApi, RefusesAScanThatWouldNotFit) {
    pc::ThreadPool pool{1, 2};
    pc::ipc::FileIndexApi::Options options;
    options.memory_headroom = [] { return std::uint64_t{100}; };
    pc::ipc::FileIndexApi api(pool, small_drive, options, [](const json&) {});
    api.handle("index_start", nullptr);
    for (int i = 0; i < 500 && api.status()["state"] == "scanning"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(api.status()["state"], "failed");
    EXPECT_NE(api.status()["error"].get<std::string>().find("memory"), std::string::npos);
}
