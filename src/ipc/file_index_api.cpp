#include "ipc/file_index_api.h"

#include "ipc/hub.h"

#include <algorithm>
#include <ctime>

namespace pc::ipc {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t max_page = 500;

std::int64_t now_unix() { return static_cast<std::int64_t>(std::time(nullptr)); }

std::string text_param(const nlohmann::json& p, const char* key) {
    const auto it = p.find(key);
    if (it == p.end() || it->is_null()) return {};
    if (!it->is_string()) throw RequestError{"bad_params", std::string(key) + " must be text"};
    return it->get<std::string>();
}

std::uint64_t number_param(const nlohmann::json& p, const char* key, std::uint64_t fallback) {
    const auto it = p.find(key);
    if (it == p.end() || it->is_null()) return fallback;
    if (!it->is_number_unsigned() && !(it->is_number_integer() && it->get<std::int64_t>() >= 0)) {
        throw RequestError{"bad_params", std::string(key) + " must be a whole number, 0 or more"};
    }
    return it->get<std::uint64_t>();
}

DirId folder_param(const FileIndex& index, const nlohmann::json& p) {
    const auto path = text_param(p, "path");
    if (path.empty()) return index.root();
    const auto dir = index.find_dir(path);
    if (!dir) throw RequestError{"not_found", "no folder " + path};
    return *dir;
}

nlohmann::json totals_to_json(const std::vector<TypeTotal>& totals) {
    auto out = nlohmann::json::array();
    for (const auto& t : totals) {
        out.push_back({{"key", t.key}, {"size", t.size}, {"allocated", t.allocated}, {"files", t.files}});
    }
    return out;
}

}  // namespace

nlohmann::json entry_to_json(const FileIndex& index, EntryId id, bool with_path) {
    const auto info = index.info(id);
    nlohmann::json j{{"name", info.name},
                     {"dir", info.is_directory},
                     {"size", info.size},
                     {"allocated", info.allocated},
                     {"modified", info.modified}};
    if (with_path) j["path"] = index.path(id);
    if (info.is_directory) j["files"] = info.files;
    if (info.extra_link) j["extra_link"] = true;
    if (info.record_flags & record_flag::hidden) j["hidden"] = true;
    if (info.record_flags & record_flag::system) j["system"] = true;
    if (info.record_flags & (record_flag::compressed | record_flag::wof)) j["compressed"] = true;
    if (info.record_flags & record_flag::reparse) j["link"] = true;
    return j;
}

const std::vector<std::string>& FileIndexApi::methods() {
    static const std::vector<std::string> m{"index_status", "index_start", "index_cancel",
                                            "search",       "folder",      "biggest",      "types"};
    return m;
}

FileIndexApi::FileIndexApi(ThreadPool& pool, VolumeFactory volume, Options options,
                           std::function<void(const nlohmann::json&)> publish_status)
    : pool_(pool), volume_(std::move(volume)), options_(std::move(options)), publish_(std::move(publish_status)) {}

FileIndexApi::~FileIndexApi() { cancel_and_wait(); }

bool FileIndexApi::handles(const std::string& method) const {
    const auto& m = methods();
    return std::find(m.begin(), m.end(), method) != m.end();
}

void FileIndexApi::cancel_and_wait() {
    std::optional<std::future<void>> job;
    {
        std::lock_guard lock(mutex_);
        stop_.request_stop();
        job.swap(job_);
    }
    if (job) job->wait();
}

std::shared_ptr<const FileIndex> FileIndexApi::current() const {
    std::lock_guard lock(mutex_);
    return index_;
}

nlohmann::json FileIndexApi::status() const {
    std::lock_guard lock(mutex_);
    return status_locked();
}

nlohmann::json FileIndexApi::status_locked() const {
    nlohmann::json j{{"state", state_},
                     {"drive", options_.drive},
                     {"elevated", options_.elevated},
                     {"records_done", progress_.records_done},
                     {"records_total", progress_.records_total}};
    if (!error_.empty()) j["error"] = error_;
    if (index_) {
        j["files"] = index_->file_count();
        j["folders"] = index_->dir_count();
        j["memory_bytes"] = index_->memory_bytes();
    }
    if (finished_at_ != 0) {
        j["finished_at"] = finished_at_;
        j["seconds"] = seconds_;
        j["stats"] = {{"records_in_use", stats_.records_in_use},
                      {"damaged", stats_.damaged},
                      {"extents", stats_.extents},
                      {"bytes_read", stats_.bytes_read},
                      {"read_seconds", stats_.read_seconds},
                      {"parse_seconds", stats_.parse_seconds}};
    }
    return j;
}

std::shared_ptr<const FileIndex> FileIndexApi::ready_index() const {
    std::lock_guard lock(mutex_);
    if (!index_) {
        throw RequestError{"not_ready", state_ == "scanning" ? "the file list is still being built"
                                                             : "the file list hasn't been built yet"};
    }
    return index_;
}

nlohmann::json FileIndexApi::start() {
    nlohmann::json st;
    {
        std::lock_guard lock(mutex_);
        if (state_ == "scanning") return {{"started", false}, {"reason", "already scanning"}};
        if (job_) {
            job_->wait();  // the last job has published its result; just collect it
            job_.reset();
        }
        stop_ = std::stop_source{};
        auto token = stop_.get_token();
        auto job = pool_.try_submit([this, token] { run(token); });
        if (!job) throw RequestError{"busy", "the service is busy; try again in a few seconds"};
        job_ = std::move(*job);
        // Free the old list before building the new one, so both are never in memory at once.
        index_.reset();
        state_ = "scanning";
        error_.clear();
        progress_ = {};
        st = status_locked();
    }
    publish_(st);
    return {{"started", true}};
}

void FileIndexApi::run(std::stop_token stop) {
    const auto t0 = Clock::now();
    ScanOutcome outcome;
    try {
        auto volume = volume_();
        ScanOptions o;
        o.drive = options_.drive;
        if (options_.memory_headroom) o.max_index_bytes = options_.memory_headroom();
        {
            std::lock_guard lock(mutex_);
            allowance_ = o.max_index_bytes == ~0ull ? 0 : o.max_index_bytes;
        }
        auto last = Clock::now();
        outcome = scan_mft(*volume, o, stop, [&](const ScanProgress& p) {
            nlohmann::json st;
            {
                std::lock_guard lock(mutex_);
                progress_ = p;
                if (Clock::now() - last < options_.progress_every) return;
                last = Clock::now();
                st = status_locked();
            }
            publish_(st);
        });
    } catch (const std::bad_alloc&) {
        outcome = {};
        outcome.error = "Ran out of memory while building the file list.";
    } catch (const std::exception& e) {
        outcome = {};
        outcome.error = e.what();
    }

    nlohmann::json st;
    {
        std::lock_guard lock(mutex_);
        stats_ = outcome.stats;
        allowance_ = 0;
        seconds_ = std::chrono::duration<double>(Clock::now() - t0).count();
        finished_at_ = now_unix();
        if (outcome.index) {
            index_ = std::make_shared<const FileIndex>(std::move(*outcome.index));
            state_ = "ready";
        } else if (outcome.cancelled) {
            state_ = "cancelled";
        } else {
            state_ = "failed";
            error_ = outcome.error;
        }
        st = status_locked();
    }
    publish_(st);
}

std::uint64_t FileIndexApi::held_bytes() const {
    std::lock_guard lock(mutex_);
    if (index_) return index_->memory_bytes();
    return state_ == "scanning" ? allowance_ : 0;
}

nlohmann::json FileIndexApi::handle(const std::string& method, const nlohmann::json& params) {
    const auto& p = params.is_object() ? params : nlohmann::json::object();
    if (method == "index_status") return status();
    if (method == "index_start") return start();
    if (method == "index_cancel") {
        std::lock_guard lock(mutex_);
        stop_.request_stop();
        return {{"cancelling", state_ == "scanning"}};
    }

    const auto index = ready_index();
    if (method == "search") {
        SearchQuery q;
        q.text = text_param(p, "text");
        if (const auto inside = text_param(p, "inside"); !inside.empty()) {
            const auto dir = index->find_dir(inside);
            if (!dir) throw RequestError{"not_found", "no folder " + inside};
            q.inside = dir;
        }
        const auto kind = text_param(p, "kind");
        q.kind = kind == "files" ? SearchKind::files : kind == "folders" ? SearchKind::folders : SearchKind::both;
        q.min_size = number_param(p, "min_size", 0);
        q.max_size = number_param(p, "max_size", ~0ull);
        q.modified_after = static_cast<std::int64_t>(number_param(p, "after", 0));
        q.modified_before = static_cast<std::int64_t>(number_param(p, "before", 0));
        q.extension = text_param(p, "extension");
        if (!q.extension.empty() && q.extension.front() == '.') q.extension.erase(0, 1);
        const auto sort = text_param(p, "sort");
        q.sort = sort == "size" ? SortBy::size : sort == "modified" ? SortBy::modified : SortBy::name;
        q.descending = p.value("descending", false);
        q.offset = static_cast<std::size_t>(number_param(p, "offset", 0));
        q.limit = std::min<std::size_t>(static_cast<std::size_t>(number_param(p, "limit", 100)), max_page);
        const auto t0 = Clock::now();
        const auto r = index->search(q);
        auto items = nlohmann::json::array();
        for (const auto id : r.entries) items.push_back(entry_to_json(*index, id));
        return {{"total", r.total},
                {"items", std::move(items)},
                {"took_ms", std::chrono::duration<double, std::milli>(Clock::now() - t0).count()}};
    }
    if (method == "folder") {
        const auto dir = folder_param(*index, p);
        const auto limit = std::min<std::size_t>(static_cast<std::size_t>(number_param(p, "limit", 200)), max_page);
        auto items = nlohmann::json::array();
        for (const auto id : index->children(dir, limit)) items.push_back(entry_to_json(*index, id, false));
        auto info = entry_to_json(*index, index->dir_info(dir).id);
        nlohmann::json parent = nullptr;
        if (const auto up = index->parent_of(index->dir_info(dir).id)) parent = index->dir_path(*up);
        return {{"folder", std::move(info)}, {"parent", parent}, {"items", std::move(items)}};
    }
    if (method == "biggest") {
        const auto dir = folder_param(*index, p);
        const auto limit = std::min<std::size_t>(static_cast<std::size_t>(number_param(p, "limit", 50)), max_page);
        auto items = nlohmann::json::array();
        for (const auto id : index->biggest_files(dir, limit)) items.push_back(entry_to_json(*index, id));
        return {{"items", std::move(items)}};
    }
    if (method == "types") {
        const auto dir = folder_param(*index, p);
        return {{"categories", totals_to_json(index->space_by_category(dir))},
                {"extensions", totals_to_json(index->space_by_extension(dir, 20))}};
    }
    throw RequestError{"unknown_method", "no method named \"" + method + "\""};
}

}  // namespace pc::ipc
