#include "ipc/file_index_api.h"
#include "ipc/hub.h"
#include "fakes/mft_builder.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <map>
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

// ---------- live updates and space history (batch 4) ----------

namespace {

// A change journal fed by the test: queued batches, and the current state of each changed slot.
struct JournalState {
    std::mutex mutex;
    std::deque<pc::JournalBatch> batches;
    std::map<std::uint32_t, pc::IndexUpdate> records;
    std::int64_t next = 10;
    bool fail_next = false;

    void change(pc::IndexUpdate u) {
        std::lock_guard lock(mutex);
        records[u.slot] = u;
        batches.push_back({next + 1, {u.slot}});
        ++next;
    }
};

class FakeJournal final : public pc::ChangeJournal {
public:
    explicit FakeJournal(std::shared_ptr<JournalState> s) : s_(std::move(s)) {}
    std::optional<pc::JournalRange> range() override {
        std::lock_guard lock(s_->mutex);
        return pc::JournalRange{{1, 1, s_->next}, 0, 0};
    }
    std::optional<pc::JournalBatch> read(pc::JournalCursor c, bool, std::stop_token) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::lock_guard lock(s_->mutex);
        if (s_->fail_next) {
            s_->fail_next = false;
            return std::nullopt;
        }
        if (s_->batches.empty()) return pc::JournalBatch{c.next, {}};
        auto b = s_->batches.front();
        s_->batches.pop_front();
        return b;
    }
    std::optional<pc::IndexUpdate> record(std::uint32_t slot) override {
        std::lock_guard lock(s_->mutex);
        if (auto it = s_->records.find(slot); it != s_->records.end()) return it->second;
        pc::IndexUpdate vacant;
        vacant.slot = slot;
        return vacant;
    }

private:
    std::shared_ptr<JournalState> s_;
};

pc::IndexUpdate file_update(std::uint32_t slot, std::uint64_t parent, std::uint16_t parent_seq, std::string name,
                            std::uint64_t size) {
    pc::IndexUpdate u;
    u.slot = slot;
    u.sequence = 1;
    u.size = size;
    u.allocated = size;
    u.names.push_back({{parent, parent_seq}, std::move(name)});
    return u;
}

struct LiveFixture {
    std::filesystem::path dir = std::filesystem::path(PANOPTICONTROL_TEST_DATA_DIR) /
                                ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::shared_ptr<JournalState> journal = std::make_shared<JournalState>();
    std::atomic<int> scans{0};
    std::atomic<std::int64_t> clock{1'765'000'800};
    std::unique_ptr<pc::SpaceHistory> history;
    pc::ThreadPool pool{2, 4};
    std::unique_ptr<pc::ipc::FileIndexApi> api;

    LiveFixture() {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        history = std::make_unique<pc::SpaceHistory>(dir / "space.sqlite3");
        pc::ipc::FileIndexApi::Options o;
        o.journal = [this] { return std::make_unique<FakeJournal>(journal); };
        o.history = history.get();
        o.now = [this] { return clock.load(); };
        o.poll_every = std::chrono::milliseconds(5);
        api = std::make_unique<pc::ipc::FileIndexApi>(
            pool, [this] { ++scans; return small_drive(); }, o, [](const json&) {});
    }
    ~LiveFixture() { api.reset(); }

    json wait_ready() {
        for (int i = 0; i < 500; ++i) {
            const auto st = api->status();
            if (st["state"] == "ready") return st;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return api->status();
    }
    template <typename F>
    bool eventually(F&& f) {
        for (int i = 0; i < 300; ++i) {
            if (f()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
};

}  // namespace

TEST(FileIndexApiLive, NewFilesShowUpWithinAPollAndBigOnesAreRecorded) {
    LiveFixture f;
    f.api->handle("index_start", nullptr);
    ASSERT_EQ(f.wait_ready()["state"], "ready");
    f.journal->change(file_update(12, 5, 5, "new big.iso", 2ull << 30));
    EXPECT_TRUE(f.eventually([&] { return f.api->handle("search", {{"text", "new big"}})["total"] == 1; }));
    EXPECT_EQ(f.api->handle("folder", json::object())["folder"]["allocated"], (5ull << 30) + 12'288 + (1ull << 30) + (2ull << 30));
    const auto st = f.api->status();
    EXPECT_EQ(st["live"]["active"], true);
    EXPECT_GE(st["live"]["changes"].get<int>(), 1);
    const auto files = f.api->handle("space_new_files", json::object());
    ASSERT_EQ(files["items"].size(), 1u);
    EXPECT_EQ(files["items"][0]["path"], "C:\\new big.iso");
    EXPECT_EQ(files["items"][0]["kind"], "new");
}

TEST(FileIndexApiLive, AJournalThatCantBeFollowedTriggersARebuild) {
    LiveFixture f;
    f.api->handle("index_start", nullptr);
    ASSERT_EQ(f.wait_ready()["state"], "ready");
    {
        std::lock_guard lock(f.journal->mutex);
        f.journal->fail_next = true;
    }
    EXPECT_TRUE(f.eventually([&] { return f.scans.load() == 2 && f.api->status()["state"] == "ready"; }));
}

TEST(FileIndexApiLive, HourlyTotalsGiveGrowthAndWatchedFolderAlerts) {
    LiveFixture f;
    f.api->handle("index_start", nullptr);
    ASSERT_EQ(f.wait_ready()["state"], "ready");
    EXPECT_EQ(f.api->handle("watch_add", {{"path", "c:\\games"}, {"alert_bytes", 1ull << 30}})["path"], "C:\\Games");
    f.clock += 3600;
    f.journal->change(file_update(9, 8, 1, "big game.pak", 8ull << 30));  // grew by 3 GB
    EXPECT_TRUE(f.eventually([&] {
        return f.api->handle("search", {{"text", "big game"}, {"min_size", 8ull << 30}})["total"] == 1;
    }));
    f.api->record_hour();

    const auto growth = f.api->handle("space_growth", {{"period", "hour"}});
    ASSERT_FALSE(growth["since"].is_null()) << growth.dump();
    ASSERT_FALSE(growth["grew"].empty()) << growth.dump();
    EXPECT_EQ(growth["grew"][0]["path"], "C:\\Games");
    EXPECT_EQ(growth["grew"][0]["delta"], 3ll << 30);
    EXPECT_EQ(growth["drive"]["delta"], 3ll << 30);
    const auto alerts = f.api->handle("space_alerts", json::object());
    ASSERT_EQ(alerts["items"].size(), 1u);
    EXPECT_EQ(alerts["items"][0]["path"], "C:\\Games");
    const auto history = f.api->handle("space_history", {{"path", "C:\\Games"}});
    EXPECT_EQ(history["points"].size(), 2u);
    EXPECT_EQ(f.api->handle("watch_list", json::object())["items"][0]["allocated"], (8ull << 30) + 12'288);

    f.api->handle("search_save", {{"name", "Big"}, {"query", {{"min_size", 1ull << 30}}}});
    EXPECT_EQ(f.api->handle("saved_searches", json::object())["items"][0]["query"]["min_size"], 1ull << 30);
    EXPECT_EQ(f.api->handle("search_delete", {{"name", "Big"}})["deleted"], true);
    EXPECT_EQ(f.api->handle("watch_remove", {{"path", "C:\\Games"}})["removed"], true);
}

TEST(FileIndexApiLive, NewGrownAndDeletedFilesAreRecordedInOrder) {
    LiveFixture f;
    f.api.reset();
    pc::ipc::FileIndexApi::Options o;
    o.journal = [&f] { return std::make_unique<FakeJournal>(f.journal); };
    o.history = f.history.get();
    o.poll_every = std::chrono::milliseconds(5);
    f.api = std::make_unique<pc::ipc::FileIndexApi>(f.pool, small_drive, o, [](const json&) {});
    f.api->handle("index_start", nullptr);
    ASSERT_EQ(f.wait_ready()["state"], "ready");
    auto step = [&](pc::IndexUpdate u) {
        const auto before = f.api->status()["live"]["changes"].get<int>();
        f.journal->change(std::move(u));
        ASSERT_TRUE(f.eventually([&] { return f.api->status()["live"]["changes"].get<int>() > before; }));
    };
    step(file_update(12, 5, 5, "test.bin", 0));
    step(file_update(12, 5, 5, "test.bin", 64ull << 20));
    step(file_update(12, 5, 5, "test.bin", 128ull << 20));
    step(file_update(12, 5, 5, "renamed.bin", 128ull << 20));
    pc::IndexUpdate gone;
    gone.slot = 12;
    step(gone);
    const auto files = f.api->handle("space_new_files", json::object());
    EXPECT_EQ(files["items"].size(), 3u) << files.dump() << f.api->status().dump();
}

TEST(FileIndexApiLive, AReusedRecordSlotIsADeleteAndANewFileNotAShrink) {
    LiveFixture f;
    f.api->handle("index_start", nullptr);
    ASSERT_EQ(f.wait_ready()["state"], "ready");
    // Slot 10 held save.dat (10,000 B); make it big, then hand the slot to a different, tiny file.
    f.journal->change(file_update(10, 8, 1, "save.dat", 50ull << 20));
    ASSERT_TRUE(f.eventually([&] { return f.api->handle("space_new_files", json::object())["items"].size() == 1; }));
    auto reused = file_update(10, 5, 5, "index.lock", 0);
    reused.sequence = 2;  // NTFS bumps the sequence number when a slot gets a new file
    f.journal->change(reused);
    ASSERT_TRUE(f.eventually([&] { return f.api->handle("space_new_files", json::object())["items"].size() == 2; }));
    const auto items = f.api->handle("space_new_files", json::object())["items"];
    for (const auto& e : items) EXPECT_NE(e["kind"], "shrank") << items.dump();
    EXPECT_TRUE(std::any_of(items.begin(), items.end(), [](const json& e) {
        return e["kind"] == "deleted" && e["path"] == "C:\\Games\\save.dat";
    })) << items.dump();
}

