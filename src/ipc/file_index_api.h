#pragma once

// The Search and Space pages' side of the pipe: build (or rebuild) the file list on a worker,
// report progress on the "index" topic, and answer queries against the finished list.
//
// - One scan at a time, on the shared worker pool; cancel stops it between reads.
// - Rebuilding frees the old list first, so the service never holds two (memory cap).
// - Queries take a reference to the current list and run without a lock; a rebuild that
//   finishes meanwhile swaps in the new list for the next query.

#include "core/file_index.h"
#include "core/mft_scan.h"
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
#include <stop_token>
#include <string>
#include <vector>

namespace pc::ipc {

class FileIndexApi {
public:
    using VolumeFactory = std::function<std::unique_ptr<VolumeReader>()>;
    struct Options {
        std::string drive = "C:";
        std::function<std::uint64_t()> memory_headroom;  // bytes the index may use; empty = no limit
        std::chrono::milliseconds progress_every{500};
        bool elevated = false;  // shown to the window: scans need administrator rights
    };

    static const std::vector<std::string>& methods();  // index_status, index_start, ...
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
    // For tests and the console benchmark: the finished list, if any.
    std::shared_ptr<const FileIndex> current() const;

    // Memory the file list holds: its size when ready, its whole allowance while building
    // (the build's peak is not known until the count is done), 0 otherwise. For the self-check.
    std::uint64_t held_bytes() const;

private:
    nlohmann::json start();
    void run(std::stop_token stop);
    nlohmann::json status_locked() const;
    std::shared_ptr<const FileIndex> ready_index() const;  // throws not_ready

    ThreadPool& pool_;
    VolumeFactory volume_;
    Options options_;
    std::function<void(const nlohmann::json&)> publish_;

    mutable std::mutex mutex_;
    std::uint64_t allowance_ = 0;  // set aside while scanning
    std::string state_ = "empty";  // empty, scanning, ready, failed, cancelled
    std::shared_ptr<const FileIndex> index_;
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
