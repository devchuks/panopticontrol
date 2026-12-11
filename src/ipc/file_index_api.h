#pragma once

// The Search and Space pages' side of the pipe: build (or rebuild) the file list on a worker,
// report progress on the "index" topic, and answer queries against the finished list.
//
// - One scan at a time, on the shared worker pool; cancel stops it between reads.
// - Rebuilding frees the old list first, so the service never holds two (memory cap).
// - Queries take a shared lock on the list; live updates from the change journal take an
//   exclusive one (batch 4). A rebuild that finishes meanwhile swaps in the new list.
// - Live updates (batch 4): one watcher thread polls the change journal about once a second,
//   re-reads changed files, applies them, records big file changes, closes hourly space totals
//   and checks watched folders for growth alerts. The journal position is taken before each
//   scan, so changes made during the scan are replayed afterwards.

#include "core/file_index.h"
#include "core/change_journal.h"
#include "core/mft_scan.h"
#include "core/space_history.h"
#include "core/thread_pool.h"
#include "core/volume_reader.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace pc::ipc {

class FileIndexApi {
public:
    using VolumeFactory = std::function<std::unique_ptr<VolumeReader>()>;
    using JournalFactory = std::function<std::unique_ptr<ChangeJournal>()>;
    struct Options {
        std::string drive = "C:";
        std::function<std::uint64_t()> memory_headroom;  // bytes the index may use; empty = no limit
        std::chrono::milliseconds progress_every{500};
        bool elevated = false;  // shown to the window: scans need administrator rights
        // Batch 4. Without a journal there are no live updates; without history, no space history.
        JournalFactory journal;
        SpaceHistory* history = nullptr;
        std::string excluded_path;                        // the app's own data folder, "C:\...\Panopticontrol"
        std::function<std::int64_t()> now;                // Unix seconds; empty = the system clock
        std::chrono::milliseconds poll_every{1000};
        std::uint64_t event_min_bytes = 10ull << 20;      // record file changes at least this big
        std::uint64_t tracked_min_bytes = 1ull << 30;     // folders 2-3 levels deep tracked hourly from here
    };

    static const std::vector<std::string>& methods();  // index_status, index_start, ..., space_growth, ...
    static constexpr const char* topic = "index";

    FileIndexApi(ThreadPool& pool, VolumeFactory volume, Options options,
                 std::function<void(const nlohmann::json&)> publish_status);
    ~FileIndexApi();
    FileIndexApi(const FileIndexApi&) = delete;
    FileIndexApi& operator=(const FileIndexApi&) = delete;

    bool handles(const std::string& method) const;
    // Answers one request; throws ipc::RequestError for bad input or a list that isn't ready.
    nlohmann::json handle(const std::string& method, const nlohmann::json& params);

    nlohmann::json status() const;
    void cancel_and_wait();
    // For tests and the console benchmark: the finished list, if any (don't read it while live
    // updates may run; use handle()).
    std::shared_ptr<const FileIndex> current() const;
    // Close the current hour's space totals now (tests; the watcher does it every hour).
    void record_hour();

    // Memory the file list holds: its size when ready, its whole allowance while building
    // (the build's peak is not known until the count is done), 0 otherwise. For the self-check.
    std::uint64_t held_bytes() const;

private:
    struct Reader {  // a ready list plus a shared lock on its contents
        std::shared_ptr<FileIndex> index;
        std::shared_lock<std::shared_mutex> lock;
    };
    nlohmann::json start();
    void run(std::stop_token stop);
    nlohmann::json status_locked() const;
    Reader ready_index() const;  // throws not_ready
    std::int64_t now() const;
    void watch_loop(std::stop_token stop);
    bool poll_journal(std::stop_token stop);  // false: the journal can't be followed; rebuild
    void record_changes(const std::vector<FileChange>& changes, std::int64_t time);
    nlohmann::json handle_space(const std::string& method, const nlohmann::json& p);
    SpaceHistory& history() const;  // throws unavailable

    ThreadPool& pool_;
    VolumeFactory volume_;
    Options options_;
    std::function<void(const nlohmann::json&)> publish_;

    mutable std::mutex mutex_;
    std::uint64_t allowance_ = 0;  // set aside while scanning
    std::string state_ = "empty";  // empty, scanning, ready, failed, cancelled
    std::shared_ptr<FileIndex> index_;
    mutable std::shared_mutex contents_;  // guards the list's contents (live updates vs queries)
    // Live updates (watcher thread; journal_ and cursor_ under mutex_).
    std::shared_ptr<ChangeJournal> journal_;
    std::optional<JournalCursor> cursor_;
    std::shared_ptr<ChangeJournal> pending_journal_;  // taken before a scan, live once it finishes
    std::optional<JournalCursor> pending_cursor_;
    std::chrono::steady_clock::time_point last_publish_{};
    std::uint64_t live_changes_ = 0;
    std::int64_t last_change_ = 0;
    std::int64_t recorded_hour_ = 0;
    std::mutex record_mutex_;  // one record_hour at a time (watcher vs pipe thread)
    std::string live_error_;
    std::jthread watcher_;
    ScanProgress progress_;
    ScanStats stats_;
    std::string error_;
    std::int64_t finished_at_ = 0;
    double seconds_ = 0;
    std::stop_source stop_;
    std::optional<std::future<void>> job_;
};

// One file or folder as the window sees it.
nlohmann::json entry_to_json(const FileIndex& index, EntryId id, bool with_path = true);

}  // namespace pc::ipc
