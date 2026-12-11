#include "core/space_history.h"

#include "core/sqlite_file_limit.h"

#include <mutex>
#include <stdexcept>

namespace pc {
namespace {

void check(sqlite3* db, int result) {
    if (result != SQLITE_OK && result != SQLITE_DONE && result != SQLITE_ROW) {
        throw std::runtime_error(std::string("space history: ") + (db ? sqlite3_errmsg(db) : "SQLite error"));
    }
}

void exec(sqlite3* db, const char* sql) { check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr)); }

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        sqlite3_stmt* stmt = nullptr;
        const int result = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        stmt_.reset(stmt);
        check(db, result);
    }
    Statement& integer(int index, std::int64_t value) {
        check(db_, sqlite3_bind_int64(stmt_.get(), index, value));
        return *this;
    }
    Statement& text(int index, const std::string& value) {
        check(db_, sqlite3_bind_text(stmt_.get(), index, value.c_str(), static_cast<int>(value.size()),
                                     SQLITE_TRANSIENT));
        return *this;
    }
    bool row() {
        const int result = sqlite3_step(stmt_.get());
        check(db_, result);
        return result == SQLITE_ROW;
    }
    std::int64_t i64(int column) const { return sqlite3_column_int64(stmt_.get(), column); }
    bool is_null(int column) const { return sqlite3_column_type(stmt_.get(), column) == SQLITE_NULL; }
    std::uint64_t u64(int column) const { return static_cast<std::uint64_t>(i64(column)); }
    std::string str(int column) const {
        const auto* t = sqlite3_column_text(stmt_.get(), column);
        return t ? reinterpret_cast<const char*>(t) : "";
    }
    void reset() {
        sqlite3_reset(stmt_.get());
        sqlite3_clear_bindings(stmt_.get());
    }

private:
    sqlite3* db_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, &sqlite3_finalize};
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { exec(db_, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (active_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void commit() {
        exec(db_, "COMMIT");
        active_ = false;
    }

private:
    sqlite3* db_;
    bool active_ = true;
};

SpaceTotal total_from(const Statement& s, int first) {
    return {s.str(first), s.u64(first + 1), s.u64(first + 2), s.u64(first + 3)};
}

}  // namespace

struct SpaceHistory::Impl {
    SqliteFileLimit file_limit;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, &sqlite3_close};
    mutable std::mutex mutex;

    Impl(const std::filesystem::path& database, std::uint64_t cap) : file_limit(cap, cap / 4) {
        const auto path = database.u8string();
        sqlite3* handle = nullptr;
        const int opened = sqlite3_open_v2(reinterpret_cast<const char*>(path.c_str()), &handle,
                                           SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                                           file_limit.name());
        db.reset(handle);
        check(handle, opened);
        exec(handle, "PRAGMA page_size=4096; PRAGMA journal_mode=TRUNCATE; PRAGMA synchronous=FULL; "
                     "PRAGMA temp_store=MEMORY; PRAGMA cache_size=-512;");
        const auto pages = "PRAGMA max_page_count=" + std::to_string(cap / 4096);
        exec(handle, pages.c_str());
        exec(handle, R"sql(
            CREATE TABLE IF NOT EXISTS folder_hour(
                hour INTEGER NOT NULL, path TEXT NOT NULL,
                size INTEGER NOT NULL, allocated INTEGER NOT NULL, files INTEGER NOT NULL,
                PRIMARY KEY(path, hour)) WITHOUT ROWID;
            CREATE INDEX IF NOT EXISTS folder_hour_by_hour ON folder_hour(hour);
            CREATE TABLE IF NOT EXISTS type_hour(
                hour INTEGER NOT NULL, category TEXT NOT NULL,
                size INTEGER NOT NULL, allocated INTEGER NOT NULL, files INTEGER NOT NULL,
                PRIMARY KEY(hour, category)) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS file_event(
                time INTEGER NOT NULL, path TEXT NOT NULL, kind TEXT NOT NULL,
                size INTEGER NOT NULL, delta INTEGER NOT NULL);
            CREATE INDEX IF NOT EXISTS file_event_by_time ON file_event(time);
            CREATE TABLE IF NOT EXISTS watched(
                path TEXT PRIMARY KEY, alert_bytes INTEGER NOT NULL, added INTEGER NOT NULL);
            CREATE TABLE IF NOT EXISTS saved_search(
                name TEXT PRIMARY KEY, query TEXT NOT NULL, saved INTEGER NOT NULL);
            CREATE TABLE IF NOT EXISTS growth_alert(
                time INTEGER NOT NULL, path TEXT NOT NULL, grew INTEGER NOT NULL);
        )sql");
    }

    void record(const char* table_sql, std::int64_t hour, const std::vector<SpaceTotal>& rows) {
        Transaction t(db.get());
        Statement s(db.get(), table_sql);
        for (const auto& r : rows) {
            s.integer(1, hour).text(2, r.key).integer(3, static_cast<std::int64_t>(r.size))
                .integer(4, static_cast<std::int64_t>(r.allocated)).integer(5, static_cast<std::int64_t>(r.files));
            s.row();
            s.reset();
        }
        t.commit();
    }
};

SpaceHistory::SpaceHistory(const std::filesystem::path& database, std::uint64_t cap_bytes)
    : impl_(std::make_unique<Impl>(database, cap_bytes)) {}
SpaceHistory::~SpaceHistory() = default;

void SpaceHistory::record_folders(std::int64_t hour, const std::vector<SpaceTotal>& folders) {
    std::lock_guard lock(impl_->mutex);
    impl_->record("INSERT OR REPLACE INTO folder_hour(hour,path,size,allocated,files) VALUES(?1,?2,?3,?4,?5)",
                  hour, folders);
}

void SpaceHistory::record_types(std::int64_t hour, const std::vector<SpaceTotal>& types) {
    std::lock_guard lock(impl_->mutex);
    impl_->record("INSERT OR REPLACE INTO type_hour(hour,category,size,allocated,files) VALUES(?1,?2,?3,?4,?5)",
                  hour, types);
}

std::vector<SpacePoint> SpaceHistory::folder_series(const std::string& path, std::int64_t since) const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(),
                "SELECT hour,path,size,allocated,files FROM folder_hour WHERE path=?1 AND hour>=?2 ORDER BY hour");
    s.text(1, path).integer(2, since);
    std::vector<SpacePoint> out;
    while (s.row()) out.push_back({s.i64(0), total_from(s, 1)});
    return out;
}

std::vector<SpacePoint> SpaceHistory::type_series(std::int64_t since) const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(),
                "SELECT hour,category,size,allocated,files FROM type_hour WHERE hour>=?1 ORDER BY hour,category");
    s.integer(1, since);
    std::vector<SpacePoint> out;
    while (s.row()) out.push_back({s.i64(0), total_from(s, 1)});
    return out;
}

std::vector<SpaceTotal> SpaceHistory::folders_at(std::int64_t time, std::int64_t* hour) const {
    std::lock_guard lock(impl_->mutex);
    Statement h(impl_->db.get(), "SELECT max(hour) FROM folder_hour WHERE hour<=?1");
    h.integer(1, time);
    std::vector<SpaceTotal> out;
    if (!h.row() || h.is_null(0)) return out;
    const auto at = h.i64(0);
    if (hour) *hour = at;
    Statement s(impl_->db.get(), "SELECT path,size,allocated,files FROM folder_hour WHERE hour=?1");
    s.integer(1, at);
    while (s.row()) out.push_back(total_from(s, 0));
    return out;
}

std::optional<SpaceTotal> SpaceHistory::folder_at(const std::string& path, std::int64_t time) const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(),
                "SELECT path,size,allocated,files FROM folder_hour WHERE path=?1 AND hour<=?2 ORDER BY hour DESC LIMIT 1");
    s.text(1, path).integer(2, time);
    if (!s.row()) return std::nullopt;
    return total_from(s, 0);
}

void SpaceHistory::add_events(const std::vector<FileEvent>& events) {
    if (events.empty()) return;
    std::lock_guard lock(impl_->mutex);
    Transaction t(impl_->db.get());
    Statement s(impl_->db.get(), "INSERT INTO file_event(time,path,kind,size,delta) VALUES(?1,?2,?3,?4,?5)");
    for (const auto& e : events) {
        s.integer(1, e.time).text(2, e.path).text(3, e.kind).integer(4, static_cast<std::int64_t>(e.size))
            .integer(5, e.delta);
        s.row();
        s.reset();
    }
    t.commit();
}

std::vector<FileEvent> SpaceHistory::events(std::int64_t since, std::size_t limit, std::uint64_t min_bytes) const {
    return events_in_range(since, INT64_MAX, limit, min_bytes);
}

std::vector<FileEvent> SpaceHistory::events_in_range(std::int64_t from, std::int64_t to,
                                                     std::size_t limit, std::uint64_t min_bytes) const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(),
                "SELECT time,path,kind,size,delta FROM file_event WHERE time>=?1 AND time<?2 AND abs(delta)>=?3 "
                "ORDER BY abs(delta) DESC LIMIT ?4");
    s.integer(1, from).integer(2, to).integer(3, static_cast<std::int64_t>(min_bytes))
        .integer(4, static_cast<std::int64_t>(limit));
    std::vector<FileEvent> out;
    while (s.row()) out.push_back({s.i64(0), s.str(1), s.str(2), s.u64(3), s.i64(4)});
    return out;
}

void SpaceHistory::watch(const std::string& path, std::uint64_t alert_bytes, std::int64_t now) {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(),
                "INSERT INTO watched(path,alert_bytes,added) VALUES(?1,?2,?3) "
                "ON CONFLICT(path) DO UPDATE SET alert_bytes=excluded.alert_bytes");
    s.text(1, path).integer(2, static_cast<std::int64_t>(alert_bytes)).integer(3, now);
    s.row();
}

bool SpaceHistory::unwatch(const std::string& path) {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "DELETE FROM watched WHERE path=?1");
    s.text(1, path);
    s.row();
    return sqlite3_changes(impl_->db.get()) > 0;
}

std::vector<Watch> SpaceHistory::watches() const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "SELECT path,alert_bytes,added FROM watched ORDER BY path");
    std::vector<Watch> out;
    while (s.row()) out.push_back({s.str(0), s.u64(1), s.i64(2)});
    return out;
}

void SpaceHistory::save_search(const std::string& name, const std::string& query, std::int64_t now) {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "INSERT OR REPLACE INTO saved_search(name,query,saved) VALUES(?1,?2,?3)");
    s.text(1, name).text(2, query).integer(3, now);
    s.row();
}

bool SpaceHistory::delete_search(const std::string& name) {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "DELETE FROM saved_search WHERE name=?1");
    s.text(1, name);
    s.row();
    return sqlite3_changes(impl_->db.get()) > 0;
}

std::vector<SavedSearch> SpaceHistory::searches() const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "SELECT name,query,saved FROM saved_search ORDER BY name");
    std::vector<SavedSearch> out;
    while (s.row()) out.push_back({s.str(0), s.str(1), s.i64(2)});
    return out;
}

void SpaceHistory::add_alert(const GrowthAlert& alert) {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "INSERT INTO growth_alert(time,path,grew) VALUES(?1,?2,?3)");
    s.integer(1, alert.time).text(2, alert.path).integer(3, alert.grew);
    s.row();
}

std::vector<GrowthAlert> SpaceHistory::alerts(std::int64_t since) const {
    std::lock_guard lock(impl_->mutex);
    Statement s(impl_->db.get(), "SELECT time,path,grew FROM growth_alert WHERE time>=?1 ORDER BY time DESC");
    s.integer(1, since);
    std::vector<GrowthAlert> out;
    while (s.row()) out.push_back({s.i64(0), s.str(1), s.i64(2)});
    return out;
}

void SpaceHistory::maintain(std::int64_t now) {
    std::lock_guard lock(impl_->mutex);
    auto* db = impl_->db.get();
    Transaction t(db);
    const std::int64_t hourly_cutoff = now - hourly_days * 86400;
    const std::int64_t daily_cutoff = now - daily_days * 86400;
    // Older than a month: keep only the last hour of each day.
    for (const char* table : {"folder_hour", "type_hour"}) {
        const std::string thin = std::string("DELETE FROM ") + table +
            " WHERE hour<?1 AND hour <> (SELECT max(h.hour) FROM " + table + " h WHERE h.hour/86400 = " + table +
            ".hour/86400)";
        Statement s(db, thin.c_str());
        s.integer(1, hourly_cutoff);
        s.row();
        const std::string drop = std::string("DELETE FROM ") + table + " WHERE hour<?1";
        Statement d(db, drop.c_str());
        d.integer(1, daily_cutoff);
        d.row();
    }
    Statement e(db, "DELETE FROM file_event WHERE time<?1 OR rowid NOT IN "
                    "(SELECT rowid FROM file_event ORDER BY time DESC LIMIT ?2)");
    e.integer(1, hourly_cutoff).integer(2, static_cast<std::int64_t>(max_events));
    e.row();
    Statement a(db, "DELETE FROM growth_alert WHERE rowid NOT IN "
                    "(SELECT rowid FROM growth_alert ORDER BY time DESC LIMIT ?1)");
    a.integer(1, static_cast<std::int64_t>(max_alerts));
    a.row();
    t.commit();
}

}  // namespace pc
