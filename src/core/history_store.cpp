#include "core/history_store.h"

#include "core/sqlite_file_limit.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace pc {
namespace {

class HistoryError : public std::runtime_error {
public:
    HistoryError(sqlite3* db, int code)
        : std::runtime_error(db ? sqlite3_errmsg(db) : "Could not open SQLite history"), code_(code) {}
    int code() const { return code_; }

private:
    int code_;
};

void check(sqlite3* db, int result) {
    if (result != SQLITE_OK) {
        throw HistoryError(db, result);
    }
}

void exec(sqlite3* db, const char* sql) {
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        sqlite3_stmt* stmt = nullptr;
        const int result = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        stmt_.reset(stmt);
        check(db, result);
    }

    void integer(int index, sqlite3_int64 value) {
        check(db_, sqlite3_bind_int64(stmt_.get(), index, value));
    }

    void real(int index, double value) {
        check(db_, sqlite3_bind_double(stmt_.get(), index, value));
    }

    void text(int index, const std::string& value) {
        check(db_, sqlite3_bind_text(stmt_.get(), index, value.c_str(),
                                    static_cast<int>(value.size()), SQLITE_TRANSIENT));
    }

    void null(int index) { check(db_, sqlite3_bind_null(stmt_.get(), index)); }

    bool row() {
        const int result = sqlite3_step(stmt_.get());
        if (result != SQLITE_ROW && result != SQLITE_DONE) {
            throw HistoryError(db_, result);
        }
        return result == SQLITE_ROW;
    }

    sqlite3_int64 get_integer(int column) const { return sqlite3_column_int64(stmt_.get(), column); }
    double get_real(int column) const { return sqlite3_column_double(stmt_.get(), column); }
    bool is_null(int column) const { return sqlite3_column_type(stmt_.get(), column) == SQLITE_NULL; }
    std::string get_text(int column) const {
        return reinterpret_cast<const char*>(sqlite3_column_text(stmt_.get(), column));
    }

    void reset() { check(db_, sqlite3_reset(stmt_.get())); }

private:
    sqlite3* db_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, &sqlite3_finalize};
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { exec(db_, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (active_) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    void commit() {
        exec(db_, "COMMIT");
        active_ = false;
    }

private:
    sqlite3* db_;
    bool active_ = true;
};

int pragma_int(sqlite3* db, const char* sql) {
    Statement statement(db, sql);
    if (!statement.row()) {
        throw std::runtime_error("SQLite did not return a PRAGMA value");
    }
    return static_cast<int>(statement.get_integer(0));
}

std::int64_t align_down(std::int64_t value, int period) {
    const auto remainder = value % period;
    return value - (remainder < 0 ? remainder + period : remainder);
}

void prune(sqlite3* db) {
    exec(db, R"sql(
        DELETE FROM process_history WHERE (start, pid, started) IN (
            SELECT start, pid, started FROM process_history ORDER BY start, pid, started LIMIT 128
        )
    )sql");
    if (sqlite3_changes(db) != 0) {
        return;
    }
    // Then the older of the two time-series tables, so neither is emptied to keep the other.
    const auto oldest = [db](const char* sql) -> std::optional<std::int64_t> {
        Statement query(db, sql);
        if (!query.row() || query.is_null(0)) {
            return std::nullopt;
        }
        return query.get_integer(0);
    };
    const auto metrics = oldest("SELECT MIN(start) FROM history");
    const auto sensors = oldest("SELECT MIN(start) FROM sensor_history");
    if (sensors && (!metrics || *sensors <= *metrics)) {
        exec(db, R"sql(
            DELETE FROM sensor_history WHERE (start, resolution, series) IN (
                SELECT start, resolution, series FROM sensor_history
                ORDER BY start, resolution, series LIMIT 128
            )
        )sql");
        return;
    }
    exec(db, R"sql(
        DELETE FROM history WHERE (resolution, start, metric) IN (
            SELECT resolution, start, metric FROM history
            ORDER BY start, resolution, metric LIMIT 128
        )
    )sql");
}

std::string bounded_text(std::string_view value, std::size_t max_bytes) {
    auto length = std::min(value.size(), max_bytes);
    if (length < value.size()) {
        while (length > 0 && (static_cast<unsigned char>(value[length]) & 0xc0) == 0x80) {
            --length;
        }
    }
    return std::string(value.substr(0, length));
}

std::string json_text(const nlohmann::json& value) {
    return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

void bind_event(Statement& statement, const std::string& source, const HealthEvent& event) {
    statement.text(1, source);
    statement.text(2, event.key);
    statement.integer(3, event.time);
    statement.text(4, event.kind);
    statement.text(5, bounded_text(event.provider, 160));
    if (event.code) {
        statement.integer(6, *event.code);
    } else {
        statement.null(6);
    }
    statement.text(7, bounded_text(event.title, 384));
    statement.text(8, bounded_text(event.detail, 1536));
    const auto facts = event.facts.is_object() ? json_text(event.facts) : std::string("{}");
    statement.text(9, facts.size() <= 2048 ? facts : "{}");
}

HealthRecord read_health_event(const Statement& query) {
    HealthEvent event;
    event.key = query.get_text(2);
    event.time = query.get_integer(3);
    event.kind = query.get_text(4);
    event.provider = query.get_text(5);
    if (!query.is_null(6)) {
        event.code = query.get_integer(6);
    }
    event.title = query.get_text(7);
    event.detail = query.get_text(8);
    event.facts = nlohmann::json::parse(query.get_text(9));
    return {query.get_integer(0), query.get_text(1), std::move(event)};
}

std::vector<ProcessMinute> read_process_minutes(Statement& query) {
    std::vector<ProcessMinute> minutes;
    while (query.row()) {
        const auto start = query.get_integer(0);
        if (minutes.empty() || minutes.back().start != start) {
            minutes.push_back({start, {}});
        }
        ProcessUsage usage;
        usage.id = {static_cast<std::uint32_t>(query.get_integer(1)),
                    static_cast<std::uint64_t>(query.get_integer(2))};
        usage.name = query.get_text(3);
        if (!query.is_null(4)) {
            usage.cpu_percent = query.get_real(4);
        }
        if (!query.is_null(5)) {
            usage.ram_bytes = static_cast<std::uint64_t>(query.get_integer(5));
        }
        minutes.back().leaders.push_back(std::move(usage));
    }
    return minutes;
}

struct RollUpSql {
    const char* first;   // ?1 resolution, ?2 cutoff
    const char* merge;   // ?1 parent width, ?2 start, ?3 child resolution, ?4 end
    const char* remove;  // ?1 child resolution, ?2 start, ?3 end
};

constexpr RollUpSql metric_roll_up{
    "SELECT start FROM history WHERE resolution=?1 AND start<?2 ORDER BY start LIMIT 1",
    R"sql(
        INSERT INTO history(resolution, start, metric, sum, count)
            SELECT ?1, ?2, metric, SUM(sum), SUM(count) FROM history
            WHERE resolution=?3 AND start>=?2 AND start<?4 GROUP BY metric
        ON CONFLICT(resolution, start, metric)
            DO UPDATE SET sum=history.sum+excluded.sum, count=history.count+excluded.count
    )sql",
    "DELETE FROM history WHERE resolution=?1 AND start>=?2 AND start<?3",
};

constexpr RollUpSql sensor_roll_up{
    "SELECT start FROM sensor_history WHERE resolution=?1 AND start<?2 ORDER BY start LIMIT 1",
    R"sql(
        INSERT INTO sensor_history(start, resolution, series, sum, count, min, max)
            SELECT ?2, ?1, series, SUM(sum), SUM(count), MIN(min), MAX(max) FROM sensor_history
            WHERE resolution=?3 AND start>=?2 AND start<?4 GROUP BY series
        ON CONFLICT(start, resolution, series) DO UPDATE SET
            sum=sensor_history.sum+excluded.sum, count=sensor_history.count+excluded.count,
            min=min(sensor_history.min, excluded.min), max=max(sensor_history.max, excluded.max)
    )sql",
    "DELETE FROM sensor_history WHERE resolution=?1 AND start>=?2 AND start<?3",
};

void roll_up(sqlite3* db, HistoryResolution child, HistoryResolution parent, std::int64_t before,
             const RollUpSql& sql = metric_roll_up) {
    const int source = static_cast<int>(child);
    const int width = static_cast<int>(parent);
    const std::int64_t cutoff = align_down(before, width);
    for (int batch = 0; batch < 8; ++batch) {
        std::int64_t start;
        {
            Statement first(db, sql.first);
            first.integer(1, source);
            first.integer(2, cutoff);
            if (!first.row()) {
                return;
            }
            start = align_down(first.get_integer(0), width);
        }
        Transaction transaction(db);
        Statement merge(db, sql.merge);
        merge.integer(1, width);
        merge.integer(2, start);
        merge.integer(3, source);
        merge.integer(4, start + width);
        merge.row();

        Statement remove(db, sql.remove);
        remove.integer(1, source);
        remove.integer(2, start);
        remove.integer(3, start + width);
        remove.row();
        transaction.commit();
    }
}

}  // namespace

struct HistoryStore::Impl {
    SqliteFileLimit file_limit;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, &sqlite3_close};
    int max_pages = 0;
    bool network_ready = false;
    bool health_ready = false;

    Impl(const std::filesystem::path& database, HistoryLimits limits)
        : file_limit(limits.database_bytes, limits.journal_bytes) {
        const auto path = database.u8string();
        sqlite3* handle = nullptr;
        const int opened = sqlite3_open_v2(reinterpret_cast<const char*>(path.c_str()), &handle,
                                           SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                               SQLITE_OPEN_FULLMUTEX,
                                           file_limit.name());
        db.reset(handle);
        check(handle, opened);
        exec(handle, "PRAGMA page_size=4096; PRAGMA journal_mode=TRUNCATE; "
                     "PRAGMA synchronous=FULL; PRAGMA temp_store=MEMORY; "
                     "PRAGMA cache_size=-1024; PRAGMA threads=0;");

        const int page_size = pragma_int(handle, "PRAGMA page_size");
        max_pages = static_cast<int>(std::min<std::uint64_t>(limits.database_bytes /
                                                               static_cast<unsigned>(page_size),
                                                           1'000'000'000));
        if (max_pages < 4) {
            throw std::runtime_error("SQLite cap leaves too few usable pages");
        }
        const auto cap = "PRAGMA max_page_count=" + std::to_string(max_pages);
        if (pragma_int(handle, cap.c_str()) != max_pages) {
            throw std::runtime_error("Existing SQLite history exceeds the page limit");
        }
        exec(handle, R"sql(
            CREATE TABLE IF NOT EXISTS history(
                resolution INTEGER NOT NULL,
                start INTEGER NOT NULL,
                metric INTEGER NOT NULL,
                sum REAL NOT NULL,
                count INTEGER NOT NULL,
                PRIMARY KEY(resolution, start, metric)
            ) WITHOUT ROWID;
            CREATE INDEX IF NOT EXISTS history_by_time ON history(start, resolution, metric);
            CREATE TABLE IF NOT EXISTS process_history(
                start INTEGER NOT NULL,
                pid INTEGER NOT NULL,
                started INTEGER NOT NULL,
                name TEXT NOT NULL,
                cpu REAL,
                ram INTEGER,
                PRIMARY KEY(start, pid, started)
            ) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS sensor_history(
                start INTEGER NOT NULL,
                resolution INTEGER NOT NULL,
                series TEXT NOT NULL,
                sum REAL NOT NULL,
                count INTEGER NOT NULL,
                min REAL NOT NULL,
                max REAL NOT NULL,
                PRIMARY KEY(start, resolution, series)
            ) WITHOUT ROWID;
        )sql");
    }

    sqlite3* network_db() {
        if (!network_ready) {
            exec(db.get(), R"sql(
                CREATE TABLE IF NOT EXISTS network_usage(
                    day INTEGER NOT NULL,
                    adapter TEXT NOT NULL,
                    name TEXT NOT NULL,
                    received INTEGER NOT NULL,
                    sent INTEGER NOT NULL,
                    observed_seconds INTEGER NOT NULL,
                    PRIMARY KEY(day, adapter)
                ) WITHOUT ROWID;
                CREATE TABLE IF NOT EXISTS network_settings(
                    key TEXT NOT NULL PRIMARY KEY,
                    value TEXT NOT NULL
                ) WITHOUT ROWID;
            )sql");
            network_ready = true;
        }
        return db.get();
    }

    sqlite3* health_db() {
        if (!health_ready) {
            Transaction transaction(db.get());
            exec(db.get(), R"sql(
                CREATE TABLE IF NOT EXISTS health_event(
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    source TEXT NOT NULL, source_key TEXT NOT NULL, time INTEGER NOT NULL,
                    kind TEXT NOT NULL, provider TEXT NOT NULL, code INTEGER,
                    title TEXT NOT NULL, detail TEXT NOT NULL, facts TEXT NOT NULL,
                    UNIQUE(source, source_key)
                );
                CREATE INDEX IF NOT EXISTS health_event_time ON health_event(time, id);
                CREATE INDEX IF NOT EXISTS health_event_kind ON health_event(kind, time, id);
                CREATE TABLE IF NOT EXISTS health_source(
                    name TEXT PRIMARY KEY,
                    state TEXT NOT NULL,
                    attempted_at INTEGER NOT NULL,
                    observed_at INTEGER,
                    cursor TEXT NOT NULL,
                    data TEXT
                ) WITHOUT ROWID;
            )sql");
            transaction.commit();
            health_ready = true;
        }
        return db.get();
    }

    void append(const MinuteBucket& bucket) {
        Transaction transaction(db.get());
        Statement statement(db.get(), R"sql(
            INSERT INTO history(resolution, start, metric, sum, count) VALUES(60, ?1, ?2, ?3, ?4)
            ON CONFLICT(resolution, start, metric)
                DO UPDATE SET sum=history.sum+excluded.sum, count=history.count+excluded.count
        )sql");
        for (std::size_t metric = 0; metric < bucket.metrics.size(); ++metric) {
            const auto& value = bucket.metrics[metric];
            if (value.count == 0) {
                continue;
            }
            statement.integer(1, bucket.start);
            statement.integer(2, static_cast<sqlite3_int64>(metric));
            statement.real(3, value.sum);
            statement.integer(4, value.count);
            statement.row();
            statement.reset();
        }
        transaction.commit();
    }

    void append_sensors(const SensorMinute& minute) {
        Transaction transaction(db.get());
        Statement write(db.get(), R"sql(
            INSERT INTO sensor_history(start, resolution, series, sum, count, min, max)
                VALUES(?1, 60, ?2, ?3, ?4, ?5, ?6)
            ON CONFLICT(start, resolution, series) DO UPDATE SET
                sum=sensor_history.sum+excluded.sum, count=sensor_history.count+excluded.count,
                min=min(sensor_history.min, excluded.min), max=max(sensor_history.max, excluded.max)
        )sql");
        for (const auto& [series, total] : minute.series) {
            if (total.count == 0) {
                continue;
            }
            write.integer(1, minute.start);
            write.text(2, series);
            write.real(3, total.sum);
            write.integer(4, total.count);
            write.real(5, total.min);
            write.real(6, total.max);
            write.row();
            write.reset();
        }
        transaction.commit();
    }

    void prune_if_needed() {
        const int pages = pragma_int(db.get(), "PRAGMA page_count");
        const int threshold = max_pages - std::max(1, max_pages / 10);
        if (pages < threshold) {
            return;
        }
        const int free_pages = pragma_int(db.get(), "PRAGMA freelist_count");
        if (pages - free_pages >= threshold) {
            prune(db.get());
        }
    }

    void append_processes(const ProcessMinute& minute) {
        Transaction transaction(db.get());
        Statement write(db.get(), R"sql(
            INSERT INTO process_history(start,pid,started,name,cpu,ram) VALUES(?1,?2,?3,?4,?5,?6)
            ON CONFLICT(start,pid,started) DO UPDATE SET
                name=excluded.name,
                cpu=coalesce(max(process_history.cpu,excluded.cpu),process_history.cpu,excluded.cpu),
                ram=coalesce(max(process_history.ram,excluded.ram),process_history.ram,excluded.ram)
        )sql");
        for (const auto& entry : minute.leaders) {
            write.integer(1, minute.start);
            write.integer(2, entry.id.pid);
            write.integer(3, static_cast<sqlite3_int64>(entry.id.started));
            write.text(4, entry.name);
            if (entry.cpu_percent) {
                write.real(5, *entry.cpu_percent);
            } else {
                write.null(5);
            }
            if (entry.ram_bytes) {
                write.integer(6, static_cast<sqlite3_int64>(*entry.ram_bytes));
            } else {
                write.null(6);
            }
            write.row();
            write.reset();
        }

        // A restart in the same minute can add new candidates. Keep only the leaders.
        Statement trim(db.get(), R"sql(
            DELETE FROM process_history WHERE start=?1 AND (pid,started) NOT IN (
                SELECT pid,started FROM (
                    SELECT pid,started FROM process_history WHERE start=?1 AND cpu IS NOT NULL
                    ORDER BY cpu DESC,pid,started LIMIT ?2
                )
                UNION
                SELECT pid,started FROM (
                    SELECT pid,started FROM process_history WHERE start=?1 AND ram IS NOT NULL
                    ORDER BY ram DESC,pid,started LIMIT ?2
                )
            )
        )sql");
        trim.integer(1, minute.start);
        trim.integer(2, static_cast<sqlite3_int64>(leaders_per_metric));
        trim.row();
        transaction.commit();
    }
};

HistoryStore::HistoryStore(const std::filesystem::path& database, HistoryLimits limits)
    : impl_(std::make_unique<Impl>(database, limits)) {}

HistoryStore::~HistoryStore() = default;

void HistoryStore::append_network(std::span<const NetworkUsageRow> usage, int oldest_day) {
    if (usage.empty()) return;
    impl_->prune_if_needed();
    const auto db = impl_->network_db();
    Transaction transaction(db);
    Statement expire(db, "DELETE FROM network_usage WHERE day < ?1");
    expire.integer(1, oldest_day);
    expire.row();
    Statement write(db, R"sql(
        INSERT INTO network_usage(day,adapter,name,received,sent,observed_seconds)
        VALUES(?1,?2,?3,?4,?5,?6)
        ON CONFLICT(day,adapter) DO UPDATE SET name=excluded.name,
            received=network_usage.received+excluded.received,
            sent=network_usage.sent+excluded.sent,
            observed_seconds=network_usage.observed_seconds+excluded.observed_seconds
    )sql");
    for (const auto& row : usage) {
        write.integer(1, row.day);
        write.text(2, row.adapter);
        write.text(3, row.name);
        write.integer(4, row.received);
        write.integer(5, row.sent);
        write.integer(6, row.observed_seconds);
        write.row();
        write.reset();
    }
    transaction.commit();
}

std::vector<NetworkUsageRow> HistoryStore::network_usage(int first_day, int last_day) {
    Statement read(impl_->network_db(), R"sql(
        SELECT day,adapter,name,received,sent,observed_seconds FROM network_usage
        WHERE day BETWEEN ?1 AND ?2 ORDER BY day,adapter
    )sql");
    read.integer(1, first_day);
    read.integer(2, last_day);
    std::vector<NetworkUsageRow> usage;
    while (read.row()) {
        usage.push_back({static_cast<int>(read.get_integer(0)), read.get_text(1), read.get_text(2),
                         read.get_integer(3), read.get_integer(4), read.get_integer(5)});
    }
    return usage;
}

std::optional<std::string> HistoryStore::network_setting(const std::string& key) {
    Statement read(impl_->network_db(), "SELECT value FROM network_settings WHERE key=?1");
    read.text(1, key);
    return read.row() ? std::optional(read.get_text(0)) : std::nullopt;
}

void HistoryStore::set_network_setting(const std::string& key, const std::string& value) {
    Statement write(impl_->network_db(), R"sql(
        INSERT INTO network_settings(key,value) VALUES(?1,?2)
        ON CONFLICT(key) DO UPDATE SET value=excluded.value
    )sql");
    write.text(1, key);
    write.text(2, value);
    write.row();
}

void HistoryStore::append(const MinuteBucket& bucket) {
    impl_->prune_if_needed();
    try {
        impl_->append(bucket);
    } catch (const HistoryError& e) {
        if (e.code() != SQLITE_FULL) {
            throw;
        }
        prune(impl_->db.get());
        impl_->append(bucket);
    }
}

void HistoryStore::maintain(std::int64_t now) {
    constexpr std::int64_t day = static_cast<int>(HistoryResolution::day);
    roll_up(impl_->db.get(), HistoryResolution::minute, HistoryResolution::hour, now - 7 * day);
    roll_up(impl_->db.get(), HistoryResolution::hour, HistoryResolution::day, now - 90 * day);
    roll_up(impl_->db.get(), HistoryResolution::minute, HistoryResolution::hour, now - 7 * day,
            sensor_roll_up);
    roll_up(impl_->db.get(), HistoryResolution::hour, HistoryResolution::day, now - 90 * day,
            sensor_roll_up);
    Statement expire(impl_->db.get(), R"sql(
        DELETE FROM process_history WHERE (start,pid,started) IN (
            SELECT start,pid,started FROM process_history WHERE start<?1
            ORDER BY start,pid,started LIMIT 512
        )
    )sql");
    expire.integer(1, now - 7 * day);
    expire.row();
}

void HistoryStore::append_processes(const ProcessMinute& minute) {
    if (minute.leaders.empty()) {
        return;
    }
    impl_->prune_if_needed();
    try {
        impl_->append_processes(minute);
    } catch (const HistoryError& e) {
        if (e.code() != SQLITE_FULL) {
            throw;
        }
        prune(impl_->db.get());
        impl_->append_processes(minute);
    }
}

std::vector<ProcessMinute> HistoryStore::recent_process_minutes() {
    Statement query(impl_->db.get(), R"sql(
        SELECT start,pid,started,name,cpu,ram FROM process_history
        WHERE start IN (SELECT DISTINCT start FROM process_history ORDER BY start DESC LIMIT 5)
        ORDER BY start DESC,cpu DESC,ram DESC,pid,started
    )sql");
    return read_process_minutes(query);
}

std::vector<ProcessMinute> HistoryStore::process_minutes(std::int64_t from, std::int64_t to) {
    Statement query(impl_->db.get(), R"sql(
        SELECT start,pid,started,name,cpu,ram FROM process_history
        WHERE start>=?1 AND start<?2 ORDER BY start,pid,started
    )sql");
    query.integer(1, from);
    query.integer(2, to);
    return read_process_minutes(query);
}

std::vector<TimedMetric> HistoryStore::metrics_in_range(std::int64_t from, std::int64_t to, unsigned limit) {
    Statement query(impl_->db.get(), R"sql(
        SELECT start,resolution,metric,sum,count FROM history
        WHERE start>?1-86400 AND start<?2 AND start+resolution>?1
        ORDER BY start DESC, metric LIMIT ?3
    )sql");
    query.integer(1, from);
    query.integer(2, to);
    query.integer(3, limit);
    std::vector<TimedMetric> points;
    while (query.row()) {
        points.push_back({query.get_integer(0), static_cast<HistoryResolution>(query.get_integer(1)),
                          static_cast<Metric>(query.get_integer(2)), {query.get_real(3), query.get_integer(4)}});
    }
    return points;
}

void HistoryStore::import_health(const HealthBatch& batch) {
    const bool complete = batch.state == "ready" || batch.state == "empty";
    const bool usable = complete || batch.state == "partial";
    if (batch.source.empty() || batch.source.size() > 72 || batch.source == "bookmark" ||
        batch.state.empty() || batch.state.size() > 28 || batch.checked_at < 0 ||
        (batch.cursor && batch.cursor->size() > 8192) || batch.events.size() > health_batch_limit ||
        (!usable && (batch.cursor || batch.data || !batch.events.empty()))) {
        throw std::invalid_argument("Invalid health source batch");
    }
    const auto data = batch.data ? std::optional(json_text(*batch.data)) : std::nullopt;
    if (data && data->size() > health_snapshot_bytes) {
        throw std::invalid_argument("Health snapshot exceeds its cap");
    }
    auto* db = impl_->health_db();
    Transaction transaction(db);
    Statement expire(db, "DELETE FROM health_event WHERE time<?1 AND kind<>'bookmark'");
    expire.integer(1, std::max<std::int64_t>(0, batch.checked_at - health_retention_seconds));
    expire.row();

    Statement insert(db, R"sql(
        INSERT INTO health_event(source,source_key,time,kind,provider,code,title,detail,facts)
        VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)
        ON CONFLICT(source,source_key) DO NOTHING
    )sql");
    for (const auto& event : batch.events) {
        if (event.time < 0 || event.key.empty() || event.key.size() > 1024 ||
            health_kind_label(event.kind).empty() || event.kind == "bookmark") {
            throw std::invalid_argument("Invalid timeline event");
        }
        if (event.time < batch.checked_at - health_retention_seconds) {
            continue;
        }
        bind_event(insert, batch.source, event);
        insert.row();
        insert.reset();
    }

    Statement cap(db, R"sql(
        DELETE FROM health_event WHERE id IN (
            SELECT id FROM health_event WHERE kind<>'bookmark'
            ORDER BY time DESC,id DESC LIMIT -1 OFFSET ?1
        )
    )sql");
    cap.integer(1, health_event_limit);
    cap.row();

    Statement write(db, R"sql(
        INSERT INTO health_source(name,state,attempted_at,observed_at,cursor,data)
        VALUES(?1,?2,?3,?4,coalesce(?5,''),?6)
        ON CONFLICT(name) DO UPDATE SET
            state=excluded.state,
            attempted_at=excluded.attempted_at,
            observed_at=coalesce(excluded.observed_at,health_source.observed_at),
            cursor=coalesce(?5,health_source.cursor),
            data=coalesce(excluded.data,health_source.data)
        WHERE excluded.attempted_at>=health_source.attempted_at
    )sql");
    write.text(1, batch.source);
    write.text(2, batch.state);
    write.integer(3, batch.checked_at);
    if (complete) {
        write.integer(4, batch.checked_at);
    } else {
        write.null(4);
    }
    if (batch.cursor) {
        write.text(5, *batch.cursor);
    } else {
        write.null(5);
    }
    if (data) {
        write.text(6, *data);
    } else {
        write.null(6);
    }
    write.row();
    transaction.commit();
}

HealthSourceState HistoryStore::health_source(const std::string& name) {
    Statement read(impl_->health_db(),
                   "SELECT state,attempted_at,observed_at,cursor,data FROM health_source WHERE name=?1");
    read.text(1, name);
    HealthSourceState state{name, "not_checked", 0, std::nullopt, {}, nullptr};
    if (read.row()) {
        state.state = read.get_text(0);
        state.attempted_at = read.get_integer(1);
        if (!read.is_null(2)) {
            state.observed_at = read.get_integer(2);
        }
        state.cursor = read.get_text(3);
        if (!read.is_null(4)) {
            state.data = nlohmann::json::parse(read.get_text(4));
        }
    }
    return state;
}

HealthPage HistoryStore::health_events(std::int64_t from, std::int64_t to, const std::string& kind,
                                       std::optional<HealthCursor> before, std::size_t limit) {
    limit = std::clamp<std::size_t>(limit, 1, health_page_limit);
    Statement read(impl_->health_db(), R"sql(
        SELECT id,source,source_key,time,kind,provider,code,title,detail,facts FROM health_event
        WHERE time>=?1 AND time<?2 AND (?3='' OR kind=?3) AND (time,id)<(?4,?5)
        ORDER BY time DESC,id DESC LIMIT ?6
    )sql");
    read.integer(1, from);
    read.integer(2, to);
    read.text(3, kind);
    read.integer(4, before ? before->time : to);
    read.integer(5, before ? before->id : 0);
    read.integer(6, static_cast<std::int64_t>(limit) + 1);
    HealthPage page;
    while (read.row()) {
        if (page.records.size() == limit) {
            const auto& last = page.records.back();
            page.next = HealthCursor{last.event.time, last.id};
            break;
        }
        page.records.push_back(read_health_event(read));
    }
    return page;
}

nlohmann::json HistoryStore::health_counts(std::int64_t from, std::int64_t to) {
    Statement read(impl_->health_db(), "SELECT kind,count(*) FROM health_event "
                                      "WHERE time>=?1 AND time<?2 GROUP BY kind");
    read.integer(1, from);
    read.integer(2, to);
    auto counts = nlohmann::json::object();
    while (read.row()) {
        counts[read.get_text(0)] = read.get_integer(1);
    }
    return counts;
}

HealthRecord HistoryStore::save_health_bookmark(std::int64_t now, const std::string& note,
                                                const std::string& request_key) {
    if (now < 0 || note.size() > 512 || request_key.size() > 96) {
        throw std::invalid_argument("Invalid bookmark");
    }
    auto* db = impl_->health_db();
    Transaction transaction(db);
    std::string key = request_key;
    if (key.empty()) {
        Statement random(db, "SELECT lower(hex(randomblob(16)))");
        random.row();
        key = random.get_text(0);
    }
    {
        Statement find(db, R"sql(
            SELECT id,source,source_key,time,kind,provider,code,title,detail,facts FROM health_event
            WHERE source='bookmark' AND source_key=?1
        )sql");
        find.text(1, key);
        if (find.row()) {
            auto existing = read_health_event(find);
            transaction.commit();
            return existing;
        }
    }
    Statement count(db, "SELECT count(*) FROM health_event WHERE kind='bookmark'");
    count.row();
    if (count.get_integer(0) >= static_cast<std::int64_t>(health_bookmark_limit)) {
        throw std::length_error("Bookmark limit reached");
    }
    HealthEvent event{now, key, "bookmark", "Panopticontrol", std::nullopt, "Slowdown marked", note,
                      nlohmann::json::object()};
    Statement write(db, R"sql(
        INSERT INTO health_event(source,source_key,time,kind,provider,code,title,detail,facts)
        VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)
    )sql");
    bind_event(write, "bookmark", event);
    write.row();
    const auto id = sqlite3_last_insert_rowid(db);
    transaction.commit();
    return {id, "bookmark", std::move(event)};
}

std::optional<MetricTotal> HistoryStore::read(HistoryResolution resolution, std::int64_t start,
                                            Metric metric) {
    Statement statement(impl_->db.get(), "SELECT sum, count FROM history "
                                         "WHERE resolution=?1 AND start=?2 AND metric=?3");
    statement.integer(1, static_cast<int>(resolution));
    statement.integer(2, start);
    statement.integer(3, static_cast<std::int64_t>(metric));
    if (!statement.row()) {
        return std::nullopt;
    }
    return MetricTotal{statement.get_real(0), statement.get_integer(1)};
}

std::vector<MetricHistoryPoint> HistoryStore::recent_metric(HistoryResolution resolution, Metric metric,
                                                          unsigned limit) {
    Statement query(impl_->db.get(), "SELECT start, sum, count FROM history "
                                    "WHERE resolution=?1 AND metric=?2 ORDER BY start DESC LIMIT ?3");
    query.integer(1, static_cast<int>(resolution));
    query.integer(2, static_cast<sqlite3_int64>(metric));
    query.integer(3, limit);
    std::vector<MetricHistoryPoint> points;
    while (query.row()) {
        points.push_back({query.get_integer(0), {query.get_real(1), query.get_integer(2)}});
    }
    return points;
}

void HistoryStore::append_sensors(const SensorMinute& minute) {
    if (minute.series.empty()) {
        return;
    }
    impl_->prune_if_needed();
    try {
        impl_->append_sensors(minute);
    } catch (const HistoryError& e) {
        if (e.code() != SQLITE_FULL) {
            throw;
        }
        prune(impl_->db.get());
        impl_->append_sensors(minute);
    }
}

std::vector<SensorHistoryPoint> HistoryStore::sensor_history(std::int64_t from, std::int64_t to,
                                                             std::int64_t bucket_seconds) {
    if (bucket_seconds <= 0) {
        throw std::invalid_argument("bucket_seconds must be positive");
    }
    // Rows are at most a day wide, so only rows starting after from - 1 day can overlap.
    Statement query(impl_->db.get(), R"sql(
        SELECT series, (start / ?3) * ?3 AS bucket, SUM(sum), SUM(count), MIN(min), MAX(max)
        FROM sensor_history
        WHERE start > ?1 - 86400 AND start < ?2 AND start + resolution > ?1
        GROUP BY series, bucket ORDER BY series, bucket
    )sql");
    query.integer(1, from);
    query.integer(2, to);
    query.integer(3, bucket_seconds);
    std::vector<SensorHistoryPoint> points;
    while (query.row()) {
        points.push_back({query.get_text(0), query.get_integer(1),
                          {query.get_real(2), query.get_integer(3), query.get_real(4), query.get_real(5)}});
    }
    return points;
}

std::uintmax_t history_file_bytes(const std::filesystem::path& database) {
    auto journal = database;
    journal += "-journal";
    const auto size = [](const std::filesystem::path& path) {
        return std::filesystem::exists(path) ? std::filesystem::file_size(path) : 0;
    };
    return size(database) + size(journal);
}

}  // namespace pc
