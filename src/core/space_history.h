#pragma once

// Space over time (batch 4): hourly totals for a bounded set of folders and for each file type,
// big file changes seen in the change journal, watched folders with growth alerts, and saved
// searches. Its own capped SQLite file (default 20 MB), separate from the readings history.
// Thread-safe: one internal mutex around the connection.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pc {

struct SpaceTotal {         // a folder (path) or a file type (category name) at one hour
    std::string key;
    std::uint64_t size = 0;
    std::uint64_t allocated = 0;
    std::uint64_t files = 0;
};

struct SpacePoint {
    std::int64_t hour = 0;  // Unix seconds, start of the hour
    SpaceTotal total;
};

struct FileEvent {          // a big file appeared, grew, shrank or was deleted
    std::int64_t time = 0;
    std::string path;
    std::string kind;       // "new", "grew", "shrank", "deleted"
    std::uint64_t size = 0;      // on disk, after (0 if deleted)
    std::int64_t delta = 0;      // on disk, after - before
};

struct Watch {
    std::string path;
    std::uint64_t alert_bytes = 0;  // alert if it grows more than this within an hour (0 = no alert)
    std::int64_t added = 0;
};

struct SavedSearch {
    std::string name;
    std::string query;  // the search request's parameters, as JSON text
    std::int64_t saved = 0;
};

struct GrowthAlert {
    std::int64_t time = 0;
    std::string path;
    std::int64_t grew = 0;  // bytes on disk in the last hour
};

class SpaceHistory {
public:
    static constexpr std::uint64_t default_cap = 20ull * 1024 * 1024;
    static constexpr std::int64_t hourly_days = 31;   // hourly rows kept this long, then one per day
    static constexpr std::int64_t daily_days = 400;
    static constexpr std::size_t max_events = 20'000;
    static constexpr std::size_t max_alerts = 1'000;

    explicit SpaceHistory(const std::filesystem::path& database, std::uint64_t cap_bytes = default_cap);
    ~SpaceHistory();

    // Hourly totals; writing the same hour again replaces it (the latest value of the hour wins).
    void record_folders(std::int64_t hour, const std::vector<SpaceTotal>& folders);
    void record_types(std::int64_t hour, const std::vector<SpaceTotal>& types);
    std::vector<SpacePoint> folder_series(const std::string& path, std::int64_t since) const;
    std::vector<SpacePoint> type_series(std::int64_t since) const;
    // Every tracked folder at the latest recorded hour at or before `time`.
    std::vector<SpaceTotal> folders_at(std::int64_t time, std::int64_t* hour = nullptr) const;
    std::optional<SpaceTotal> folder_at(const std::string& path, std::int64_t time) const;

    void add_events(const std::vector<FileEvent>& events);
    // Biggest change first; only changes of at least min_bytes either way.
    std::vector<FileEvent> events(std::int64_t since, std::size_t limit, std::uint64_t min_bytes = 0) const;
    std::vector<FileEvent> events_in_range(std::int64_t from, std::int64_t to, std::size_t limit,
                                           std::uint64_t min_bytes = 0) const;

    void watch(const std::string& path, std::uint64_t alert_bytes, std::int64_t now);
    bool unwatch(const std::string& path);
    std::vector<Watch> watches() const;

    void save_search(const std::string& name, const std::string& query, std::int64_t now);
    bool delete_search(const std::string& name);
    std::vector<SavedSearch> searches() const;

    void add_alert(const GrowthAlert& alert);
    std::vector<GrowthAlert> alerts(std::int64_t since) const;

    // Thin out old hourly rows to one per day, drop very old rows and extra events/alerts.
    void maintain(std::int64_t now);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pc
