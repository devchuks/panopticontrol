#include "core/history_store.h"

#include "core/sqlite_file_limit.h"

#include <algorithm>
#include <stdexcept>
#include <string>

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

    bool row() {
        const int result = sqlite3_step(stmt_.get());
        if (result != SQLITE_ROW && result != SQLITE_DONE) {
            throw HistoryError(db_, result);
        }
        return result == SQLITE_ROW;
    }

    sqlite3_int64 get_integer(int column) const { return sqlite3_column_int64(stmt_.get(), column); }
    double get_real(int column) const { return sqlite3_column_double(stmt_.get(), column); }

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
        DELETE FROM history WHERE (resolution, start, metric) IN (
            SELECT resolution, start, metric FROM history
            ORDER BY start, resolution, metric LIMIT 128
        )
    )sql");
}

void roll_up(sqlite3* db, HistoryResolution child, HistoryResolution parent, std::int64_t before) {
    const int source = static_cast<int>(child);
    const int width = static_cast<int>(parent);
    const std::int64_t cutoff = align_down(before, width);
    for (int batch = 0; batch < 8; ++batch) {
        std::int64_t start;
        {
            Statement first(db, "SELECT start FROM history WHERE resolution=?1 AND start<?2 "
                                "ORDER BY start LIMIT 1");
            first.integer(1, source);
            first.integer(2, cutoff);
            if (!first.row()) {
                return;
            }
            start = align_down(first.get_integer(0), width);
        }
        Transaction transaction(db);
        Statement merge(db, R"sql(
            INSERT INTO history(resolution, start, metric, sum, count)
                SELECT ?1, ?2, metric, SUM(sum), SUM(count) FROM history
                WHERE resolution=?3 AND start>=?2 AND start<?4 GROUP BY metric
            ON CONFLICT(resolution, start, metric)
                DO UPDATE SET sum=history.sum+excluded.sum, count=history.count+excluded.count
        )sql");
        merge.integer(1, width);
        merge.integer(2, start);
        merge.integer(3, source);
        merge.integer(4, start + width);
        merge.row();

        Statement remove(db, "DELETE FROM history WHERE resolution=?1 AND start>=?2 AND start<?3");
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
        )sql");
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
};

HistoryStore::HistoryStore(const std::filesystem::path& database, HistoryLimits limits)
    : impl_(std::make_unique<Impl>(database, limits)) {}

HistoryStore::~HistoryStore() = default;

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

std::uintmax_t history_file_bytes(const std::filesystem::path& database) {
    auto journal = database;
    journal += "-journal";
    const auto size = [](const std::filesystem::path& path) {
        return std::filesystem::exists(path) ? std::filesystem::file_size(path) : 0;
    };
    return size(database) + size(journal);
}

}  // namespace pc
