#include "platform/windows_network.h"

#include "platform/pipe_security_win.h"

#include <gtest/gtest.h>
#include <esent.h>
#include <psapi.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <chrono>
#include <fstream>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
constexpr auto mib = 1024u * 1024u;
constexpr auto network_table = L"{973F5D5C-1D90-4944-BE8E-24B94231A174}";

struct FixtureDatabase {
    JET_INSTANCE instance = JET_instanceNil;
    JET_SESID session = JET_sesidNil;
    JET_DBID db = JET_dbidNil;

    ~FixtureDatabase() {
        if (db != JET_dbidNil) JetCloseDatabase(session, db, 0);
        if (session != JET_sesidNil) JetEndSession(session, 0);
        if (instance != JET_instanceNil) JetTerm(instance);
    }

    void open(const fs::path& source) {
        ASSERT_GE(JetCreateInstanceW(&instance, L"Panopticontrol SRUM fixture"), 0);
        const auto folder = source.wstring() + L"\\";
        ASSERT_GE(JetSetSystemParameterW(&instance, 0, JET_paramSystemPath, 0, folder.c_str()), 0);
        ASSERT_GE(JetSetSystemParameterW(&instance, 0, JET_paramLogFilePath, 0, folder.c_str()), 0);
        ASSERT_GE(JetSetSystemParameterW(&instance, 0, JET_paramTempPath, 0,
                                        (source / L"temp.edb").c_str()), 0);
        ASSERT_GE(JetSetSystemParameterW(&instance, 0, JET_paramRecovery, 0, L"Off"), 0);
        ASSERT_GE(JetInit(&instance), 0);
        ASSERT_GE(JetBeginSessionW(instance, &session, nullptr, nullptr), 0);
        ASSERT_GE(JetCreateDatabaseW(session, (source / L"SRUDB.dat").c_str(), nullptr, &db, 0), 0);
    }
};

struct FixtureTable {
    JET_SESID session;
    JET_TABLEID table = JET_tableidNil;

    explicit FixtureTable(FixtureDatabase& database, const wchar_t* name) : session(database.session) {
        EXPECT_GE(JetCreateTableW(session, database.db, name, 1, 100, &table), 0);
    }
    ~FixtureTable() { if (table != JET_tableidNil) JetCloseTable(session, table); }

    JET_COLUMNID column(const wchar_t* name, JET_COLTYP type) const {
        JET_COLUMNDEF def{};
        def.cbStruct = sizeof(def);
        def.coltyp = type;
        JET_COLUMNID id = 0;
        EXPECT_GE(JetAddColumnW(session, table, name, &def, nullptr, 0, &id), 0);
        return id;
    }

    void set(JET_COLUMNID id, const void* value, unsigned long size) const {
        ASSERT_GE(JetSetColumn(session, table, id, value, size, 0, nullptr), 0);
    }

    template<class T>
    void set(JET_COLUMNID id, const T& value) const { set(id, &value, sizeof(value)); }
};

void write_snapshot(const fs::path& source, bool large) {
    FixtureDatabase database;
    ASSERT_NO_FATAL_FAILURE(database.open(source));
    const std::int32_t user_id = 10, app_id = 20;
    {
        FixtureTable table(database, L"SruDbIdMapTable");
        const auto index = table.column(L"IdIndex", JET_coltypLong);
        const auto type = table.column(L"IdType", JET_coltypUnsignedByte);
        const auto blob = table.column(L"IdBlob", JET_coltypLongBinary);
        PSID raw_sid = nullptr;
        ASSERT_TRUE(ConvertStringSidToSidW(pc::platform::current_user_sid().c_str(), &raw_sid));
        const pc::platform::UniqueSecurityDescriptor sid(raw_sid);
        const std::uint8_t user_type = 3, app_type = 0;
        const wchar_t name[] = L"fixture.exe";
        ASSERT_GE(JetBeginTransaction(database.session), 0);
        ASSERT_GE(JetPrepareUpdate(database.session, table.table, JET_prepInsert), 0);
        table.set(index, user_id);
        table.set(type, user_type);
        table.set(blob, sid.get(), GetLengthSid(sid.get()));
        ASSERT_GE(JetUpdate(database.session, table.table, nullptr, 0, nullptr), 0);
        ASSERT_GE(JetPrepareUpdate(database.session, table.table, JET_prepInsert), 0);
        table.set(index, app_id);
        table.set(type, app_type);
        table.set(blob, name);
        ASSERT_GE(JetUpdate(database.session, table.table, nullptr, 0, nullptr), 0);
        ASSERT_GE(JetCommitTransaction(database.session, 0), 0);
    }
    FixtureTable table(database, network_table);
    const auto app = table.column(L"AppId", JET_coltypLong);
    const auto user = table.column(L"UserId", JET_coltypLong);
    const auto sent = table.column(L"BytesSent", JET_coltypLongLong);
    const auto received = table.column(L"BytesRecvd", JET_coltypLongLong);
    const auto timestamp = table.column(L"TimeStamp", JET_coltypIEEEDouble);
    const auto padding = table.column(L"FixturePadding", JET_coltypLongBinary);
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const double ole_date = static_cast<double>(now - 1) / 86400.0 + 25569.0;
    const std::int64_t tx = 7, rx = 13;
    const std::array<char, 64 * 1024> payload{};
    const auto batches = large ? 52 : 1;
    const auto rows = large ? 16 : 1;
    for (int batch = 0; batch < batches; ++batch) {
        ASSERT_GE(JetBeginTransaction(database.session), 0);
        for (int row = 0; row < rows; ++row) {
            ASSERT_GE(JetPrepareUpdate(database.session, table.table, JET_prepInsert), 0);
            table.set(app, app_id);
            table.set(user, user_id);
            table.set(sent, tx);
            table.set(received, rx);
            table.set(timestamp, ole_date);
            if (large) table.set(padding, payload);
            ASSERT_GE(JetUpdate(database.session, table.table, nullptr, 0, nullptr), 0);
        }
        ASSERT_GE(JetCommitTransaction(database.session, 0), 0);
    }
}

class SrumWindows : public testing::Test {
protected:
    const pc::DataDir fixture{fs::path(PANOPTICONTROL_TEST_DATA_DIR) /
        ("srum-fixture-" + std::to_string(GetCurrentProcessId()))};
    const pc::DataDir service{fixture.root() / "app"};
    const fs::path source = fixture.root() / "source";

    void SetUp() override {
        fixture.prepare();
        service.prepare();
        ASSERT_TRUE(fs::create_directory(source));
    }
    void TearDown() override {
        std::error_code error;
        fs::remove_all(fixture.root(), error);
        EXPECT_FALSE(error);
    }
};

std::size_t private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                              sizeof(counters))) return 0;
    return counters.PrivateUsage;
}

void file_of_size(const fs::path& path, std::uintmax_t bytes) {
    std::ofstream file(path, std::ios::binary);
    ASSERT_TRUE(file);
    file.close();
    fs::resize_file(path, bytes);
}

TEST_F(SrumWindows, ReadsLargeEseSnapshot) {
    ASSERT_NO_FATAL_FAILURE(write_snapshot(source, true));
    const auto fixture_size = fs::file_size(source / "SRUDB.dat");
    ASSERT_GT(fixture_size, 48u * mib);
    ASSERT_LE(fixture_size, 128u * mib);
    const auto baseline = private_bytes();
    ASSERT_GT(baseline, 0u);
    auto peak = baseline;
    std::jthread sampler([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            peak = (std::max)(peak, private_bytes());
            std::this_thread::sleep_for(1ms);
        }
    });
    const auto read = pc::platform::read_srum_network(service, source, {});
    sampler.request_stop();
    sampler.join();
    peak = (std::max)(peak, private_bytes());
    std::cout << "SRUM fixture bytes: " << fixture_size << ", private baseline bytes: " << baseline
              << ", sampled private peak bytes: " << peak << '\n';
    ASSERT_EQ(read["state"], "ok") << read.dump();
    ASSERT_EQ(read["rows"].size(), 1u);
    EXPECT_EQ(read["rows"][0]["name"], "fixture.exe");
    EXPECT_EQ(read["rows"][0]["bytes_sent"], 52 * 16 * 7);
    EXPECT_EQ(read["rows"][0]["bytes_received"], 52 * 16 * 13);
    EXPECT_TRUE(fs::is_empty(service.temp()));
}

TEST_F(SrumWindows, RefusesSnapshotOver128MiB) {
    ASSERT_NO_FATAL_FAILURE(file_of_size(source / "SRUDB.dat", 128u * mib + 1));
    const auto read = pc::platform::read_srum_network(service, source, {});
    EXPECT_EQ(read["state"], "data_budget") << read.dump();
    EXPECT_TRUE(fs::is_empty(service.temp()));
}

TEST_F(SrumWindows, RequiresRoomForTheLargestScratchPhaseAndMargin) {
    ASSERT_NO_FATAL_FAILURE(write_snapshot(source, false));
    const auto existing = service.root() / "existing-data";
    ASSERT_NO_FATAL_FAILURE(file_of_size(existing, 206u * mib));
    auto read = pc::platform::read_srum_network(service, source, {});
    ASSERT_EQ(read["state"], "ok") << read.dump();
    fs::resize_file(existing, 206u * mib + 1);
    read = pc::platform::read_srum_network(service, source, {});
    EXPECT_EQ(read["state"], "data_budget") << read.dump();
    EXPECT_TRUE(fs::is_empty(service.temp()));
}

TEST_F(SrumWindows, RemovesCopiedFileAfterInvalidSnapshot) {
    ASSERT_NO_FATAL_FAILURE(file_of_size(source / "SRUDB.dat", mib));
    const auto read = pc::platform::read_srum_network(service, source, {});
    EXPECT_EQ(read["state"], "snapshot_failed") << read.dump();
    EXPECT_TRUE(fs::is_empty(service.temp()));
}

TEST_F(SrumWindows, RemovesPartialSnapshotOnCancellation) {
    ASSERT_NO_FATAL_FAILURE(write_snapshot(source, false));
    std::stop_source stop;
    stop.request_stop();  // copy_shared opens the destination before checking the token.
    const auto read = pc::platform::read_srum_network(service, source, stop.get_token());
    EXPECT_EQ(read["state"], "cancelled") << read.dump();
    EXPECT_TRUE(fs::is_empty(service.temp()));
}

}  // namespace
