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
// Immutable once built; safe to read from several threads.

#include "core/mft_parser.h"

#include <cstdint>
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
constexpr std::uint16_t directory = 0x1, extra_link = 0x2, synthetic = 0x4, orphaned = 0x8;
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

    struct Record {  // one per MFT record, shared by all its names (20 bytes)
        std::uint32_t size_low = 0, size_high = 0;
        std::uint32_t allocated_clusters = 0;
        std::uint32_t modified = 0;  // Unix seconds, unsigned (good until 2106)
        std::uint16_t flags = 0;     // record_flag
        std::uint16_t sequence = 0;
        std::uint64_t size() const { return (std::uint64_t{size_high} << 32) | size_low; }
    };
    struct Entry {  // one per name (16 bytes)
        std::uint32_t name_offset = 0;
        std::uint16_t name_length = 0;
        std::uint16_t flags = 0;  // entry_flag
        DirId parent = no_id;
        std::uint32_t record = 0;
    };
    struct Dir {  // one per folder (48 bytes)
        EntryId entry = no_id;
        EntryId first_child = 0;
        std::uint32_t child_count = 0;
        std::uint32_t pre = no_id;   // pre-order number; a folder's subtree is [pre, last]
        std::uint32_t last = no_id;
        std::uint32_t pad = 0;
        std::uint64_t files = 0;
        std::uint64_t size = 0;
        std::uint64_t allocated = 0;
    };

    std::string_view name_of(const Entry& e) const { return {names_.data() + e.name_offset, e.name_length}; }
    std::uint64_t allocated_of(const Record& r) const { return std::uint64_t{r.allocated_clusters} * cluster_bytes_; }
    bool inside(DirId parent, DirId scope) const;
    std::unordered_map<std::string, TypeTotal> totals_by_extension(DirId scope) const;
    std::string join_path(std::vector<std::string_view>& parts) const;

    std::string drive_;              // "C:"
    std::uint32_t cluster_bytes_ = 4096;
    std::vector<char> names_;
    std::vector<Record> records_;
    std::vector<Entry> entries_;     // sorted by parent folder
    std::vector<Dir> dirs_;          // 0 = root, 1 = <orphaned>
    std::vector<std::uint32_t> dir_by_pre_;  // pre-order number -> DirId
};

// Feeds records in, any order (extension records may come before or after their base record),
// then builds the index.
class FileIndexBuilder {
public:
    FileIndexBuilder(std::string drive, std::uint32_t cluster_bytes, std::size_t expected_records);

    void add(std::uint64_t record_number, const ParsedRecord& record);
    FileIndex finish();

    // Rough bytes needed for an index of this many MFT records (used to refuse a scan that
    // would not fit in the memory cap). Based on ~22 name bytes per file on average.
    static std::uint64_t estimate_bytes(std::uint64_t records);

private:
    struct Pending {  // a name waiting for its parent folder to be known
        std::uint32_t parent_record;
        std::uint16_t parent_sequence;
    };
    void ensure_record(std::uint64_t number);

    FileIndex index_;
    std::vector<std::uint8_t> state_;  // per record: bit0 base seen, bit1 directory, bit2 in use
    std::vector<Pending> pending_;     // parallel to index_.entries_ while building
};

// UTF-16 (as stored by NTFS) to UTF-8; unpaired surrogates become U+FFFD.
void append_utf8(std::u16string_view text, std::vector<char>& out);
std::string to_utf8(std::u16string_view text);

// FILETIME (100 ns ticks since 1601) to Unix seconds, clamped to 0..UINT32_MAX.
std::uint32_t filetime_to_unix(std::uint64_t filetime);

}  // namespace pc
