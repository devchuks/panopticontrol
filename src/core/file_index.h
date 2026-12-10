#pragma once

// An in-memory list of every file and folder on one NTFS drive, built from the MFT.
// Kept compact (about 60 bytes per file) because it must fit inside the service's memory cap:
// - one shared UTF-8 name buffer instead of a string per file;
// - sizes, times and attributes stored once per MFT record (hard links share them);
// - one small entry per name (a file with two hard links has two entries);
// - folders get a slot with their totals, their children (stored next to each other) and a
//   pre-order range, so "is this inside folder X" is two comparisons.
//
// Size rules (written down in DECISIONS.md):
// - size = logical length of the main data stream; allocated = clusters on disk, using the
//   compressed size for compressed/sparse files, 0 for tiny files stored inside the MFT, plus
//   Windows' own compression stream (WofCompressedData).
// - A file with several hard links is counted once in folder totals: in the folder of the first
//   name in its record. Its other names show the size but add nothing ("extra link").
// - Files whose parent folder is missing or was reused go under a synthetic "<orphaned>" folder.
//
// Queries can share the index; the service serializes journal updates with callers.

#include "core/change_journal.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pc {

using EntryId = std::uint32_t;
using DirId = std::uint32_t;
constexpr std::uint32_t no_id = ~0u;

namespace entry_flag {
constexpr std::uint16_t directory = 0x1, extra_link = 0x2, synthetic = 0x4, orphaned = 0x8,
                        removed = 0x10, live_name = 0x20;
}
namespace record_flag {
constexpr std::uint16_t hidden = 0x1, system = 0x2, readonly = 0x4, reparse = 0x8, compressed = 0x10,
                        sparse = 0x20, encrypted = 0x40, wof = 0x80;
}

struct FileInfo {
    EntryId id = no_id;
    std::string_view name;
    bool is_directory = false;
    bool extra_link = false;
    std::uint64_t size = 0;       // files: logical size; folders: total of everything inside
    std::uint64_t allocated = 0;  // bytes on disk (folders: total inside)
    std::uint64_t files = 0;      // folders only: files inside, all levels
    std::int64_t modified = 0;    // Unix seconds (UTC); 0 if unknown
    std::uint16_t record_flags = 0;
};

enum class SearchKind { both, files, folders };
enum class SortBy { name, size, modified };

struct SearchQuery {
    std::string text;                    // case-insensitive (ASCII letters) substring of the name; empty matches all
    std::optional<DirId> inside;         // only inside this folder (all levels)
    SearchKind kind = SearchKind::both;
    std::uint64_t min_size = 0;
    std::uint64_t max_size = ~0ull;
    std::int64_t modified_after = 0;     // Unix seconds; 0 = no limit
    std::int64_t modified_before = 0;    // 0 = no limit
    std::string extension;               // lower-case, without the dot; empty = any
    SortBy sort = SortBy::name;
    bool descending = false;
    std::size_t offset = 0;
    std::size_t limit = 100;
};

struct SearchResult {
    std::vector<EntryId> entries;  // one page, already sorted
    std::size_t total = 0;         // all matches
    bool cancelled = false;
};

struct FileVersion {
    std::string path;
    bool directory = false;
    std::uint64_t size = 0;
    std::uint64_t allocated = 0;
};

struct FileChange {
    std::optional<FileVersion> before;
    std::optional<FileVersion> after;
    bool created = false;
};

struct TypeTotal {
    std::string key;  // category name, or an extension
    std::uint64_t size = 0;
    std::uint64_t allocated = 0;
    std::uint64_t files = 0;
};

class FileIndex {
public:
    FileIndex() = default;
    FileIndex(FileIndex&&) noexcept = default;
    FileIndex& operator=(FileIndex&&) noexcept = default;

    std::size_t entry_count() const { return entries_.size(); }
    std::size_t dir_count() const { return dirs_.size(); }
    static constexpr std::size_t max_live_entries = 32'768;
    bool needs_checkpoint() const;
    // Apply a batch of current NTFS records. The caller keeps the index private until commit.
    std::vector<FileChange> apply(std::span<const IndexUpdate> updates, std::string_view excluded);
    std::uint64_t file_count() const;  // files in totals (extra links not counted)
    DirId root() const { return 0; }
    // Bytes held by the index (for the budget and BUDGET.md).
    std::size_t memory_bytes() const;

    FileInfo info(EntryId id) const;
    FileInfo dir_info(DirId dir) const;
    std::optional<DirId> dir_of(EntryId id) const;  // the folder slot if this entry is a folder
    std::optional<DirId> parent_of(EntryId id) const;
    std::string path(EntryId id) const;      // "C:\\Windows\\notepad.exe"; uses the drive name given to the builder
    std::string dir_path(DirId dir) const;
    std::optional<DirId> find_dir(std::string_view path) const;  // case-insensitive (ASCII); "C:\\Users"

    // A folder's direct children, biggest (allocated) first.
    std::vector<EntryId> children(DirId dir, std::size_t limit = ~std::size_t{0}) const;
    // The biggest files (by allocated size) inside a folder, all levels.
    std::vector<EntryId> biggest_files(DirId inside, std::size_t limit) const;
    // Space by category (Video, Documents, ...) and by extension, inside a folder, biggest first.
    std::vector<TypeTotal> space_by_category(DirId inside) const;
    std::vector<TypeTotal> space_by_extension(DirId inside, std::size_t limit) const;

    SearchResult search(const SearchQuery& query, std::stop_token stop = {}) const;

private:
    friend class FileIndexBuilder;
    friend class FileIndexSnapshot;

    struct Record {  // one per MFT record slot, shared by all its names (16 bytes)
        std::uint32_t size_low = 0;      // folders: their slot number instead (folders have no data)
        std::uint16_t size_high = 0;     // 48-bit sizes: up to 256 TB
        std::uint8_t flags = 0;          // record_flag
        std::uint8_t pad = 0;
        std::uint32_t allocated_clusters = 0;
        std::uint32_t modified = 0;      // Unix seconds, unsigned (good until 2106)
        std::uint64_t size() const { return (std::uint64_t{size_high} << 32) | size_low; }
    };
    struct Entry {  // one per name (16 bytes); kept in MFT order, so names are read front to back
        std::uint32_t name_offset = 0;
        std::uint16_t name_length = 0;
        std::uint16_t flags = 0;  // entry_flag
        DirId parent = no_id;     // while building: the parent's record number
        std::uint32_t record = 0;
    };
    struct Dir {  // one per folder (48 bytes)
        EntryId entry = no_id;
        std::uint32_t first_child = 0;  // index into children_
        std::uint32_t child_count = 0;
        std::uint32_t pre = no_id;      // pre-order number; a folder's subtree is [pre, last]
        std::uint32_t last = no_id;
        std::uint32_t pad = 0;
        std::uint64_t files = 0;
        std::uint64_t size = 0;
        std::uint64_t allocated = 0;
    };

    std::span<const char> base_names() const;
    std::string_view name_of(const Entry& e) const;
    const Record& record(std::uint32_t slot) const;
    bool visible(const Entry& e) const;
    std::vector<EntryId> child_ids(DirId dir) const;
    std::vector<EntryId> links(std::uint32_t slot) const;
    std::optional<DirId> parent_slot(FileRef ref) const;
    void change_totals(DirId parent, const Dir& totals, bool add);
    std::optional<FileVersion> version(std::span<const EntryId> names) const;
    FileChange replace(const IndexUpdate& update);
    bool excluded(std::uint32_t slot, const IndexUpdate& update, std::optional<DirId> scope) const;
    std::uint64_t allocated_of(const Record& r) const { return std::uint64_t{r.allocated_clusters} * cluster_bytes_; }
    bool inside(DirId parent, DirId scope) const;
    std::unordered_map<std::string, TypeTotal> totals_by_extension(DirId scope) const;
    std::string join_path(std::vector<std::string_view>& parts) const;

    std::string drive_;              // "C:"
    std::uint32_t cluster_bytes_ = 4096;
    std::vector<char> names_;
    std::shared_ptr<const void> name_mapping_;
    std::span<const char> mapped_names_;
    std::vector<char> live_names_;
    std::vector<std::uint16_t> sequences_;
    std::size_t base_entry_count_ = 0;
    bool moved_dirs_ = false;
    std::vector<Record> records_;
    std::vector<Entry> entries_;
    std::vector<EntryId> children_;  // entries grouped by parent folder (see Dir::first_child)
    std::vector<Dir> dirs_;          // 0 = root, 1 = <orphaned>
    std::vector<std::uint32_t> dir_by_pre_;  // pre-order number -> DirId
    std::unordered_map<std::uint32_t, std::pair<Record, std::uint16_t>> new_slots_;
    std::unordered_map<std::uint32_t, std::vector<EntryId>> live_links_;
    std::unordered_map<DirId, std::vector<EntryId>> live_children_;
};

// What a first pass over the MFT counted, so the builder can reserve exactly and the scan can
// refuse before building if it won't fit.
struct IndexSizes {
    std::uint64_t slots = 0;       // MFT record slots (used or not)
    std::uint64_t names = 0;       // long names in use (one entry each)
    std::uint64_t name_bytes = 0;  // their UTF-8 length, all together
    std::uint64_t folders = 0;
};

// Feeds records in, any order (extension records may come before or after their base record),
// then builds the index.
class FileIndexBuilder {
public:
    FileIndexBuilder(std::string drive, std::uint32_t cluster_bytes, const IndexSizes& expected);
    FileIndexBuilder(std::string drive, std::uint32_t cluster_bytes, std::size_t expected_slots);

    void add(std::uint64_t record_number, const ParsedRecord& record);
    FileIndex finish();

    // Most memory the build will hold at once for an index of this size (with some slack).
    static std::uint64_t peak_bytes(const IndexSizes& sizes);
    // Count one record into `sizes` (the first pass).
    static void count(const ParsedRecord& record, IndexSizes& sizes);

private:
    void ensure_record(std::uint64_t number);

    FileIndex index_;
    std::vector<std::uint8_t> state_;        // per slot: base seen, directory, first name taken
    std::vector<std::uint16_t> sequence_;    // per slot: its sequence number (to spot reused parents)
    std::vector<std::uint16_t> parent_seq_;  // per entry: the parent reference's sequence number
};

// UTF-16 (as stored by NTFS) to UTF-8; unpaired surrogates become U+FFFD.
void append_utf8(std::u16string_view text, std::vector<char>& out);
std::string to_utf8(std::u16string_view text);

// FILETIME (100 ns ticks since 1601) to Unix seconds, clamped to 0..UINT32_MAX.
std::uint32_t filetime_to_unix(std::uint64_t filetime);

// One file's current state for FileIndex::apply, from its base record and the extension records
// its attribute list names (same size rules as a full scan). A record not in use, or one that is
// itself an extension record, gives an update with no names (the slot is vacant for the index).
IndexUpdate index_update_from(std::uint32_t slot, const ParsedRecord& base,
                              std::span<const ParsedRecord> extensions);

}  // namespace pc
