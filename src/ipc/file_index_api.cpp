#include "ipc/file_index_api.h"

#include "ipc/hub.h"

#include <algorithm>
#include <ctime>
#include <set>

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
    static const std::vector<std::string> m{
        "index_status", "index_start",    "index_cancel",        "search",          "folder",
        "biggest",      "types",          "space_growth",        "space_history",   "space_types_history",
        "space_new_files", "space_alerts", "watch_list",         "watch_add",       "watch_remove",
        "saved_searches", "search_save",  "search_delete"};
    return m;
}

FileIndexApi::FileIndexApi(ThreadPool& pool, VolumeFactory volume, Options options,
                           std::function<void(const nlohmann::json&)> publish_status)
    : pool_(pool), volume_(std::move(volume)), options_(std::move(options)), publish_(std::move(publish_status)) {
    if (options_.journal) watcher_ = std::jthread([this](std::stop_token stop) { watch_loop(stop); });
}

FileIndexApi::~FileIndexApi() { cancel_and_wait(); }

std::int64_t FileIndexApi::now() const { return options_.now ? options_.now() : now_unix(); }

bool FileIndexApi::handles(const std::string& method) const {
    const auto& m = methods();
    return std::find(m.begin(), m.end(), method) != m.end();
}

void FileIndexApi::cancel_and_wait() {
    if (watcher_.joinable() && watcher_.get_id() != std::this_thread::get_id()) {
        watcher_.request_stop();
        watcher_.join();
    }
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
        std::shared_lock read(contents_);
        j["files"] = index_->file_count();
        j["folders"] = index_->dir_count();
        j["memory_bytes"] = index_->memory_bytes();
    }
    if (options_.journal) {
        j["live"] = {{"active", static_cast<bool>(index_ && journal_ && cursor_)},
                     {"changes", live_changes_},
                     {"last_change", last_change_}};
        if (!live_error_.empty()) j["live"]["error"] = live_error_;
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

FileIndexApi::Reader FileIndexApi::ready_index() const {
    std::shared_ptr<FileIndex> index;
    {
        std::lock_guard lock(mutex_);
        if (!index_) {
            throw RequestError{"not_ready", state_ == "scanning" ? "the file list is still being built"
                                                                 : "the file list hasn't been built yet"};
        }
        index = index_;
    }
    return {index, std::shared_lock(contents_)};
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
        journal_.reset();
        cursor_.reset();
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
        // Note the journal's position first: changes made during the scan are replayed after it.
        std::shared_ptr<ChangeJournal> journal;
        std::optional<JournalCursor> cursor;
        std::string journal_error;
        if (options_.journal) {
            journal = options_.journal();
            if (auto range = journal ? journal->range() : std::nullopt) {
                cursor = range->end;
            } else {
                journal_error = "live updates are off: the drive's change journal can't be read";
                journal.reset();
            }
        }
        {
            std::lock_guard lock(mutex_);
            live_error_ = journal_error;
            pending_journal_ = journal;
            pending_cursor_ = cursor;
        }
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
            index_ = std::make_shared<FileIndex>(std::move(*outcome.index));
            state_ = "ready";
            journal_ = std::move(pending_journal_);
            cursor_ = pending_cursor_;
            recorded_hour_ = 0;  // close this hour's totals soon, as a baseline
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
    if (index_) {
        std::shared_lock read(contents_);
        return index_->memory_bytes();
    }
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

    if (method.rfind("space_", 0) == 0 || method.rfind("watch_", 0) == 0 || method == "saved_searches" ||
        method == "search_save" || method == "search_delete") {
        return handle_space(method, p);
    }

    const auto reader = ready_index();
    const auto& index = reader.index;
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

// ---------- live updates (batch 4) ----------

void FileIndexApi::watch_loop(std::stop_token stop) {
    auto nap = [&](std::chrono::milliseconds d) {
        for (auto left = d; left.count() > 0 && !stop.stop_requested(); left -= std::chrono::milliseconds(100)) {
            std::this_thread::sleep_for(std::min(left, std::chrono::milliseconds(100)));
        }
    };
    while (!stop.stop_requested()) {
        bool live = false;
        {
            std::lock_guard lock(mutex_);
            live = index_ && journal_ && cursor_;
        }
        if (!live) {
            nap(options_.poll_every);
            continue;
        }
        if (!poll_journal(stop)) {
            {
                std::lock_guard lock(mutex_);
                journal_.reset();
                cursor_.reset();
                if (live_error_.empty()) live_error_ = "the change journal could not be followed; rebuilding";
            }
            try {
                start();  // a fresh scan takes a fresh journal position
            } catch (const RequestError&) {
                nap(std::chrono::seconds(5));
            }
            continue;
        }
        const auto hour = now() / 3600 * 3600;
        bool due = false;
        {
            std::lock_guard lock(mutex_);
            due = options_.history && hour != recorded_hour_;
        }
        if (due) record_hour();
    }
}

bool FileIndexApi::poll_journal(std::stop_token stop) {
    std::shared_ptr<ChangeJournal> journal;
    std::shared_ptr<FileIndex> index;
    JournalCursor cursor;
    {
        std::lock_guard lock(mutex_);
        if (!index_ || !journal_ || !cursor_) return true;
        journal = journal_;
        index = index_;
        cursor = *cursor_;
    }
    const auto batch = journal->read(cursor, true, stop);
    if (!batch) {
        std::lock_guard lock(mutex_);
        live_error_ = "the change journal was reset or overwritten; rebuilding the file list";
        return false;
    }
    std::vector<IndexUpdate> updates;
    updates.reserve(batch->slots.size());
    for (const auto slot : batch->slots) {
        if (stop.stop_requested()) return true;  // shutting down: keep the old position
        auto update = journal->record(slot);
        if (!update) {
            std::lock_guard lock(mutex_);
            live_error_ = "a changed file could not be re-read; rebuilding the file list";
            return false;
        }
        updates.push_back(std::move(*update));
    }
    std::vector<FileChange> changes;
    bool full = false;
    if (!updates.empty()) {
        try {
            std::unique_lock write(contents_);
            changes = index->apply(updates, options_.excluded_path);
            full = index->needs_checkpoint();
        } catch (const std::exception& e) {
            std::lock_guard lock(mutex_);
            live_error_ = std::string("a live update failed (") + e.what() + "); rebuilding the file list";
            return false;
        }
    }
    const auto time = now();
    nlohmann::json st;
    bool publish = false;
    {
        std::lock_guard lock(mutex_);
        if (index_ != index || !cursor_) return true;  // rebuilt meanwhile; the new scan has its own position
        cursor_->next = batch->next;
        if (!changes.empty()) {
            live_changes_ += changes.size();
            last_change_ = time;
            const auto t = Clock::now();
            if (t - last_publish_ >= std::chrono::seconds(2)) {
                last_publish_ = t;
                publish = true;
                st = status_locked();
            }
        }
    }
    record_changes(changes, time);
    if (publish) publish_(st);
    if (full) {
        try {
            start();  // too many live changes held aside: build a compact list again
        } catch (const RequestError&) {
        }
    }
    return true;
}

void FileIndexApi::record_changes(const std::vector<FileChange>& changes, std::int64_t time) {
    if (!options_.history || changes.empty()) return;
    const auto min = static_cast<std::int64_t>(options_.event_min_bytes);
    std::vector<FileEvent> events;
    for (const auto& c : changes) {
        const bool was = c.before && !c.before->directory;
        const bool is = c.after && !c.after->directory;
        const std::int64_t before = was ? static_cast<std::int64_t>(c.before->allocated) : 0;
        const std::int64_t after = is ? static_cast<std::int64_t>(c.after->allocated) : 0;
        const auto delta = after - before;
        if (c.created && was) {
            // The record slot was reused by a different file: the old one is gone, the new one is new.
            if (before >= min) events.push_back({time, c.before->path, "deleted", 0, -before});
            if (is && after >= min) events.push_back({time, c.after->path, "new", static_cast<std::uint64_t>(after), after});
        } else if (is && (c.created || !was) && after >= min) {
            events.push_back({time, c.after->path, "new", static_cast<std::uint64_t>(after), after});
        } else if (was && !is && before >= min) {
            events.push_back({time, c.before->path, "deleted", 0, -before});
        } else if (was && is && delta >= min) {
            events.push_back({time, c.after->path, "grew", static_cast<std::uint64_t>(after), delta});
        } else if (was && is && -delta >= min) {
            events.push_back({time, c.after->path, "shrank", static_cast<std::uint64_t>(after), delta});
        }
    }
    try {
        options_.history->add_events(events);
    } catch (const std::exception& e) {
        std::lock_guard lock(mutex_);
        live_error_ = std::string("big file changes not saved: ") + e.what();
        // History is best effort: a full or locked database must not stop live updates.
    }
}

void FileIndexApi::record_hour() {
    if (!options_.history) return;
    std::lock_guard serial(record_mutex_);
    const auto time = now();
    const auto hour = time / 3600 * 3600;
    std::vector<SpaceTotal> folders, types;
    std::vector<Watch> watches;
    try {
        watches = options_.history->watches();
    } catch (const std::exception&) {
    }
    try {
        const auto reader = ready_index();
        const auto& ix = *reader.index;
        std::set<std::string> seen;
        auto add = [&](DirId dir) {
            auto path = ix.dir_path(dir);
            if (!seen.insert(path).second) return;
            const auto info = ix.dir_info(dir);
            folders.push_back({std::move(path), info.size, info.allocated, info.files});
        };
        auto walk = [&](auto& self, DirId dir, int depth) -> void {
            add(dir);
            if (depth == 3) return;
            for (const auto id : ix.children(dir)) {
                const auto child = ix.dir_of(id);
                if (!child) continue;
                if (depth == 0 || ix.dir_info(*child).allocated >= options_.tracked_min_bytes) {
                    self(self, *child, depth + 1);
                }
            }
        };
        walk(walk, ix.root(), 0);
        for (const auto& w : watches) {
            if (const auto dir = ix.find_dir(w.path)) add(*dir);
        }
        for (const auto& t : ix.space_by_category(ix.root())) types.push_back({t.key, t.size, t.allocated, t.files});
    } catch (const RequestError&) {
        return;  // no list yet
    }
    try {
        auto& h = *options_.history;
        h.record_folders(hour, folders);
        h.record_types(hour, types);
        const auto alerted = h.alerts(hour);  // at most one alert per folder per hour
        for (const auto& w : watches) {
            if (w.alert_bytes == 0) continue;
            if (std::any_of(alerted.begin(), alerted.end(), [&](const GrowthAlert& a) { return a.path == w.path; })) {
                continue;
            }
            const auto previous = h.folder_at(w.path, hour - 1);
            const auto current = std::find_if(folders.begin(), folders.end(), [&](const SpaceTotal& f) {
                return f.key == w.path;
            });
            if (!previous || current == folders.end()) continue;
            const auto grew = static_cast<std::int64_t>(current->allocated) - static_cast<std::int64_t>(previous->allocated);
            if (grew >= static_cast<std::int64_t>(w.alert_bytes)) h.add_alert({time, w.path, grew});
        }
        h.maintain(time);
    } catch (const std::exception& e) {
        std::lock_guard lock(mutex_);
        live_error_ = std::string("hourly space totals not saved: ") + e.what();
    }
    std::lock_guard lock(mutex_);
    recorded_hour_ = hour;
}

SpaceHistory& FileIndexApi::history() const {
    if (!options_.history) throw RequestError{"unavailable", "space history isn't available"};
    return *options_.history;
}

nlohmann::json FileIndexApi::handle_space(const std::string& method, const nlohmann::json& p) {
    auto& h = history();
    const auto time = now();
    auto days = [&](std::uint64_t fallback) {
        return time - static_cast<std::int64_t>(std::min<std::uint64_t>(number_param(p, "days", fallback), 400)) * 86400;
    };
    auto point_json = [](const SpacePoint& pt) {
        return nlohmann::json{{"hour", pt.hour}, {"key", pt.total.key}, {"size", pt.total.size},
                              {"allocated", pt.total.allocated}, {"files", pt.total.files}};
    };
    // A folder path as the list writes it ("C:\Users"), so it matches recorded totals.
    auto canonical = [&](const std::string& path) {
        if (path.empty()) return ready_index().index->dir_path(0);
        const auto reader = ready_index();
        const auto dir = reader.index->find_dir(path);
        if (!dir) throw RequestError{"not_found", "no folder " + path};
        return reader.index->dir_path(*dir);
    };

    if (method == "space_growth") {
        const auto period = text_param(p, "period");
        const std::int64_t seconds = period == "hour" ? 3600 : period == "week" ? 7 * 86400
                                   : period == "month" ? 30 * 86400 : 86400;
        const auto limit = std::min<std::size_t>(static_cast<std::size_t>(number_param(p, "limit", 20)), 200);
        std::int64_t at = 0;
        const auto then = h.folders_at(time - seconds, &at);
        nlohmann::json grew = nlohmann::json::array(), freed = nlohmann::json::array();
        if (then.empty()) return {{"since", nullptr}, {"grew", grew}, {"freed", freed}};
        struct Row { std::string path; std::int64_t before, now; };
        std::vector<Row> rows;
        {
            const auto reader = ready_index();
            for (const auto& f : then) {
                const auto dir = reader.index->find_dir(f.key);
                const auto cur = dir ? static_cast<std::int64_t>(reader.index->dir_info(*dir).allocated) : 0;
                rows.push_back({f.key, static_cast<std::int64_t>(f.allocated), cur});
            }
        }
        // The drive itself is a summary, not a place: leave it out of the lists.
        const auto root = ready_index().index->dir_path(0);
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.now - a.before > b.now - b.before; });
        for (const auto& r : rows) {
            if (r.path == root || r.now <= r.before || grew.size() >= limit) continue;
            grew.push_back({{"path", r.path}, {"before", r.before}, {"now", r.now}, {"delta", r.now - r.before}});
        }
        for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
            if (it->path == root || it->now >= it->before || freed.size() >= limit) continue;
            freed.push_back({{"path", it->path}, {"before", it->before}, {"now", it->now}, {"delta", it->now - it->before}});
        }
        nlohmann::json drive = nullptr;
        for (const auto& r : rows) {
            if (r.path == root) drive = {{"before", r.before}, {"now", r.now}, {"delta", r.now - r.before}};
        }
        return {{"since", at}, {"drive", drive}, {"grew", grew}, {"freed", freed}};
    }
    if (method == "space_history") {
        const auto path = canonical(text_param(p, "path"));
        auto points = nlohmann::json::array();
        for (const auto& pt : h.folder_series(path, days(7))) points.push_back(point_json(pt));
        return {{"path", path}, {"points", std::move(points)}};
    }
    if (method == "space_types_history") {
        auto points = nlohmann::json::array();
        for (const auto& pt : h.type_series(days(30))) points.push_back(point_json(pt));
        return {{"points", std::move(points)}};
    }
    if (method == "space_new_files") {
        const auto limit = std::min<std::size_t>(static_cast<std::size_t>(number_param(p, "limit", 50)), max_page);
        auto items = nlohmann::json::array();
        for (const auto& e : h.events(days(7), limit, number_param(p, "min_bytes", 0))) {
            items.push_back({{"time", e.time}, {"path", e.path}, {"kind", e.kind}, {"size", e.size}, {"delta", e.delta}});
        }
        return {{"items", std::move(items)}};
    }
    if (method == "space_alerts") {
        auto items = nlohmann::json::array();
        for (const auto& a : h.alerts(days(30))) items.push_back({{"time", a.time}, {"path", a.path}, {"grew", a.grew}});
        return {{"items", std::move(items)}};
    }
    if (method == "watch_list") {
        auto items = nlohmann::json::array();
        for (const auto& w : h.watches()) {
            nlohmann::json j{{"path", w.path}, {"alert_bytes", w.alert_bytes}, {"added", w.added}};
            try {
                const auto reader = ready_index();
                if (const auto dir = reader.index->find_dir(w.path)) {
                    j["allocated"] = reader.index->dir_info(*dir).allocated;
                }
            } catch (const RequestError&) {
            }
            items.push_back(std::move(j));
        }
        return {{"items", std::move(items)}};
    }
    if (method == "watch_add") {
        const auto raw = text_param(p, "path");
        if (raw.empty()) throw RequestError{"bad_params", "path is required"};
        const auto path = canonical(raw);
        h.watch(path, number_param(p, "alert_bytes", 1ull << 30), time);
        record_hour();  // a baseline for the new folder now, not in up to an hour
        return {{"path", path}};
    }
    if (method == "watch_remove") return {{"removed", h.unwatch(text_param(p, "path"))}};
    if (method == "saved_searches") {
        auto items = nlohmann::json::array();
        for (const auto& s : h.searches()) {
            items.push_back({{"name", s.name}, {"query", nlohmann::json::parse(s.query, nullptr, false)}, {"saved", s.saved}});
        }
        return {{"items", std::move(items)}};
    }
    if (method == "search_save") {
        const auto name = text_param(p, "name");
        if (name.empty() || name.size() > 100) throw RequestError{"bad_params", "name must be 1-100 characters"};
        const auto it = p.find("query");
        if (it == p.end() || !it->is_object()) throw RequestError{"bad_params", "query must be an object"};
        h.save_search(name, it->dump(), time);
        return {{"saved", name}};
    }
    if (method == "search_delete") return {{"deleted", h.delete_search(text_param(p, "name"))}};
    throw RequestError{"unknown_method", "no method named \"" + method + "\""};
}

}  // namespace pc::ipc

