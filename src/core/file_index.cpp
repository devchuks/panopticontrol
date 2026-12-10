#include "core/file_index.h"

#include "core/file_types.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>

namespace pc {
namespace {

constexpr std::uint64_t root_record = 5;  // NTFS: the root folder is always record 5
constexpr DirId orphan_dir = 1;
constexpr std::uint8_t seen_base = 0x1, seen_directory = 0x2, seen_first_name = 0x4;
constexpr std::size_t max_depth = 1024;  // guards path walks against damaged (looping) parents

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool iequals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return lower(x) == lower(y);
           });
}

// Case-insensitive (ASCII) "a < b".
bool iless(std::string_view a, std::string_view b) {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                        [](char x, char y) { return lower(x) < lower(y); });
}

// Case-insensitive substring test; `needle` is already lower-case.
bool icontains(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    const char first = needle[0];
    const std::size_t end = hay.size() - needle.size();
    for (std::size_t i = 0; i <= end; ++i) {
        if (lower(hay[i]) != first) continue;
        std::size_t j = 1;
        while (j < needle.size() && lower(hay[i + j]) == needle[j]) ++j;
        if (j == needle.size()) return true;
    }
    return false;
}

std::string lowered(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = lower(c);
    return out;
}

std::uint32_t clusters_for(std::uint64_t bytes, std::uint32_t cluster) {
    const auto n = (bytes + cluster - 1) / cluster;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(n, std::numeric_limits<std::uint32_t>::max()));
}

}  // namespace

// ---------- text and time helpers ----------

void append_utf8(std::u16string_view text, std::vector<char>& out) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        std::uint32_t c = text[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (text[i + 1] - 0xDC00);
            ++i;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (c >> 18)));
            out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
}

std::string to_utf8(std::u16string_view text) {
    std::vector<char> buffer;
    append_utf8(text, buffer);
    return {buffer.begin(), buffer.end()};
}

std::uint32_t filetime_to_unix(std::uint64_t filetime) {
    constexpr std::uint64_t ticks_per_second = 10'000'000;
    constexpr std::uint64_t seconds_1601_to_1970 = 11'644'473'600;
    const auto seconds = filetime / ticks_per_second;
    if (seconds <= seconds_1601_to_1970) return 0;
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(seconds - seconds_1601_to_1970, std::numeric_limits<std::uint32_t>::max()));
}

// ---------- builder ----------

namespace {
std::size_t utf8_length(std::u16string_view text) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char16_t c = text[i];
        if (c < 0x80) {
            n += 1;
        } else if (c < 0x800) {
            n += 2;
        } else if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            n += 4;
            ++i;
        } else {
            n += 3;
        }
    }
    return n;
}
}  // namespace

FileIndexBuilder::FileIndexBuilder(std::string drive, std::uint32_t cluster_bytes, const IndexSizes& expected) {
    index_.drive_ = std::move(drive);
    index_.cluster_bytes_ = cluster_bytes == 0 ? 4096 : cluster_bytes;
    const auto slots = static_cast<std::size_t>(std::max<std::uint64_t>(expected.slots, root_record + 1));
    index_.records_.reserve(slots);
    state_.reserve(slots);
    sequence_.reserve(slots);
    // The drive keeps changing between the counting pass and the build, so leave a little room:
    // one name over an exact reservation would make the vector grow by half.
    const auto names = static_cast<std::size_t>(expected.names + expected.names / 100 + 1024);
    index_.entries_.reserve(names);
    parent_seq_.reserve(names);
    index_.names_.reserve(static_cast<std::size_t>(expected.name_bytes + expected.name_bytes / 100) + 65536);
}

FileIndexBuilder::FileIndexBuilder(std::string drive, std::uint32_t cluster_bytes, std::size_t expected_slots)
    : FileIndexBuilder(std::move(drive), cluster_bytes,
                       IndexSizes{expected_slots, expected_slots, expected_slots * 20, expected_slots / 10}) {}

void FileIndexBuilder::count(const ParsedRecord& rec, IndexSizes& sizes) {
    if (!rec.in_use) return;
    if (rec.base.record == 0 && rec.is_directory) ++sizes.folders;
    for (const auto& n : rec.names) {
        if (n.space == NameSpace::dos) continue;
        ++sizes.names;
        sizes.name_bytes += utf8_length(n.name);
    }
}

std::uint64_t FileIndexBuilder::peak_bytes(const IndexSizes& s) {
    // While adding: per slot a Record + state + sequence; per name an Entry + parent sequence;
    // the names. While finishing, the parent sequences are freed before the children list
    // (4 bytes per name) and the folder table are made.
    const std::uint64_t per_slot = sizeof(FileIndex::Record) + 1 + 2;
    const std::uint64_t names = s.names + s.names / 100 + 1024;  // the builder's room for new files
    const std::uint64_t base = s.slots * per_slot + names * sizeof(FileIndex::Entry) +
                               s.name_bytes + s.name_bytes / 100 + 65536;
    const std::uint64_t finishing = std::max<std::uint64_t>(names * 2, names * 4 + s.folders * (sizeof(FileIndex::Dir) + 4));
    return (base + finishing) * 105 / 100;  // 5% slack for heap overhead
}

void FileIndexBuilder::ensure_record(std::uint64_t number) {
    if (number >= index_.records_.size()) {
        index_.records_.resize(number + 1);
        state_.resize(number + 1, 0);
        sequence_.resize(number + 1, 0);
    }
}

void FileIndexBuilder::add(std::uint64_t record_number, const ParsedRecord& rec) {
    if (!rec.in_use) return;
    const bool is_base = rec.base.record == 0;
    const std::uint64_t target = is_base ? record_number : rec.base.record;
    if (target >= no_id) return;  // beyond what the index can address (not seen on real drives)
    ensure_record(target);
    auto& r = index_.records_[target];
    auto& st = state_[target];

    if (is_base) {
        st |= seen_base;
        if (rec.is_directory) st |= seen_directory;
        sequence_[target] = rec.sequence;
    }
    if (rec.has_standard_info) {
        r.modified = filetime_to_unix(rec.modified);
        unsigned f = r.flags & record_flag::wof;
        if (rec.attributes & attr::hidden) f |= record_flag::hidden;
        if (rec.attributes & attr::system) f |= record_flag::system;
        if (rec.attributes & attr::readonly) f |= record_flag::readonly;
        if (rec.attributes & attr::reparse_point) f |= record_flag::reparse;
        if (rec.attributes & attr::compressed) f |= record_flag::compressed;
        if (rec.attributes & attr::sparse) f |= record_flag::sparse;
        if (rec.attributes & attr::encrypted) f |= record_flag::encrypted;
        r.flags = static_cast<std::uint8_t>(f);
    }
    if (rec.has_data) {
        const auto size = std::min<std::uint64_t>(rec.data_size, 0xFFFF'FFFF'FFFFull);
        r.size_low = static_cast<std::uint32_t>(size);
        r.size_high = static_cast<std::uint16_t>(size >> 32);
        r.allocated_clusters += clusters_for(rec.data_allocated, index_.cluster_bytes_);
    }
    if (rec.has_wof) {
        r.flags = static_cast<std::uint8_t>(r.flags | record_flag::wof);
        r.allocated_clusters += clusters_for(rec.wof_allocated, index_.cluster_bytes_);
    }
    for (const auto& n : rec.names) {
        if (n.space == NameSpace::dos) continue;              // 8.3 short name: the long name is listed too
        if (target == root_record && n.parent.record == root_record) continue;  // the root's own "." name
        FileIndex::Entry e;
        e.name_offset = static_cast<std::uint32_t>(index_.names_.size());
        append_utf8(n.name, index_.names_);
        e.name_length = static_cast<std::uint16_t>(
            std::min<std::size_t>(index_.names_.size() - e.name_offset, 0xFFFF));
        e.record = static_cast<std::uint32_t>(target);
        e.parent = n.parent.record >= no_id ? no_id : static_cast<std::uint32_t>(n.parent.record);
        index_.entries_.push_back(e);
        parent_seq_.push_back(n.parent.sequence);
    }
}

FileIndex FileIndexBuilder::finish() {
    auto& ix = index_;
    auto& entries = ix.entries_;
    auto& records = ix.records_;
    ensure_record(root_record);

    // 1. Drop names whose record never showed its base (a stray extension record). Mark the
    //    second and later names of a record as extra links.
    std::size_t kept = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto e = entries[i];
        auto& st = state_[e.record];
        if (!(st & seen_base)) continue;
        if (st & seen_directory) e.flags |= entry_flag::directory;
        if (st & seen_first_name) e.flags |= entry_flag::extra_link;
        st |= seen_first_name;
        entries[kept] = e;
        parent_seq_[kept] = parent_seq_[i];
        ++kept;
    }
    entries.resize(kept);
    parent_seq_.resize(kept);

    // 2. Folder slots: 0 = root, 1 = <orphaned>, then one per folder. A folder record has no
    //    file data, so its size field holds its slot number.
    ix.dirs_.assign(2, {});
    records[root_record].size_low = 0;
    records[root_record].size_high = 0;
    std::size_t folders = 2;
    for (const auto& e : entries) {
        if ((e.flags & entry_flag::directory) && !(e.flags & entry_flag::extra_link) && e.record != root_record) {
            ++folders;
        }
    }
    ix.dirs_.reserve(folders);
    for (const auto& e : entries) {
        if ((e.flags & entry_flag::directory) && !(e.flags & entry_flag::extra_link) && e.record != root_record) {
            records[e.record].size_low = static_cast<std::uint32_t>(ix.dirs_.size());
            records[e.record].size_high = 0;
            ix.dirs_.emplace_back();
        }
    }
    auto slot_of_record = [&](std::uint32_t record) -> DirId {
        return record == root_record ? DirId{0} : records[record].size_low;
    };

    // 3. Resolve each name's parent folder. A missing, reused (sequence changed) or non-folder
    //    parent sends the name to <orphaned>.
    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto& e = entries[i];
        const std::uint32_t pr = e.parent;
        const bool ok = pr < records.size() && (state_[pr] & seen_base) && (state_[pr] & seen_directory) &&
                        sequence_[pr] == parent_seq_[i] && !(pr == e.record && pr != root_record);
        if (ok) {
            e.parent = slot_of_record(pr);
        } else {
            e.parent = orphan_dir;
            e.flags |= entry_flag::orphaned;
        }
    }
    std::vector<std::uint16_t>().swap(parent_seq_);
    std::vector<std::uint16_t>().swap(sequence_);

    // The root and <orphaned> get names of their own (the root's name is the drive).
    auto add_synthetic = [&](std::string_view name, DirId parent) {
        FileIndex::Entry e;
        e.name_offset = static_cast<std::uint32_t>(ix.names_.size());
        ix.names_.insert(ix.names_.end(), name.begin(), name.end());
        e.name_length = static_cast<std::uint16_t>(name.size());
        e.flags = entry_flag::directory | entry_flag::synthetic;
        e.parent = parent;
        e.record = static_cast<std::uint32_t>(root_record);
        entries.push_back(e);
    };
    add_synthetic(ix.drive_, no_id);
    add_synthetic("<orphaned>", 0);

    auto entry_slot = [&](const FileIndex::Entry& e) -> DirId {
        if (!(e.flags & entry_flag::directory) || (e.flags & entry_flag::extra_link)) return no_id;
        if (e.flags & entry_flag::synthetic) return e.parent == no_id ? 0 : orphan_dir;
        return slot_of_record(e.record);
    };

    // 4. Children lists: each folder's names next to each other in children_ (counting sort by
    //    parent). The entries themselves stay in MFT order, so a search reads names front to back.
    for (EntryId i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (const auto slot = entry_slot(e); slot != no_id) ix.dirs_[slot].entry = i;
        if (e.parent != no_id) ++ix.dirs_[e.parent].child_count;
    }
    std::uint32_t next_start = 0;
    for (auto& d : ix.dirs_) {
        d.first_child = next_start;
        next_start += d.child_count;
        d.child_count = 0;
    }
    ix.children_.resize(next_start);
    for (EntryId i = 0; i < entries.size(); ++i) {
        const auto parent = entries[i].parent;
        if (parent == no_id) continue;
        auto& d = ix.dirs_[parent];
        ix.children_[d.first_child + d.child_count++] = i;
    }

    // 5. Pre-order numbers (depth-first from the root). Folders caught in a damaged loop are
    //    never reached; they keep no number and add to no total.
    ix.dir_by_pre_.clear();
    ix.dir_by_pre_.reserve(ix.dirs_.size());
    std::vector<std::pair<DirId, std::uint32_t>> stack;
    ix.dirs_[0].pre = 0;
    ix.dir_by_pre_.push_back(0);
    stack.push_back({0, ix.dirs_[0].first_child});
    while (!stack.empty()) {
        auto& [dir, next] = stack.back();
        const auto& d = ix.dirs_[dir];
        if (next < d.first_child + d.child_count) {
            const auto child = entry_slot(entries[ix.children_[next++]]);
            if (child != no_id && ix.dirs_[child].pre == no_id) {
                ix.dirs_[child].pre = static_cast<std::uint32_t>(ix.dir_by_pre_.size());
                ix.dir_by_pre_.push_back(child);
                stack.push_back({child, ix.dirs_[child].first_child});
            }
        } else {
            ix.dirs_[dir].last = static_cast<std::uint32_t>(ix.dir_by_pre_.size() - 1);
            stack.pop_back();
        }
    }

    // 6. Totals: each file adds to its own folder, then folders add to their parents, deepest first.
    for (const auto& e : entries) {
        if ((e.flags & (entry_flag::directory | entry_flag::extra_link)) || e.parent == no_id) continue;
        auto& d = ix.dirs_[e.parent];
        const auto& r = records[e.record];
        d.files += 1;
        d.size += r.size();
        d.allocated += ix.allocated_of(r);
    }
    for (std::size_t p = ix.dir_by_pre_.size(); p-- > 1;) {
        const auto& d = ix.dirs_[ix.dir_by_pre_[p]];
        if (d.entry == no_id) continue;
        auto& parent = ix.dirs_[entries[d.entry].parent];
        parent.files += d.files;
        parent.size += d.size;
        parent.allocated += d.allocated;
    }

    std::vector<std::uint8_t>().swap(state_);
    return std::move(ix);
}

// ---------- queries ----------

std::uint64_t FileIndex::file_count() const { return dirs_.empty() ? 0 : dirs_[0].files; }

std::size_t FileIndex::memory_bytes() const {
    return names_.capacity() + records_.capacity() * sizeof(Record) + entries_.capacity() * sizeof(Entry) +
           children_.capacity() * sizeof(EntryId) + dirs_.capacity() * sizeof(Dir) +
           dir_by_pre_.capacity() * sizeof(std::uint32_t);
}

std::optional<DirId> FileIndex::dir_of(EntryId id) const {
    if (id >= entries_.size()) return std::nullopt;
    const auto& e = entries_[id];
    if (!(e.flags & entry_flag::directory) || (e.flags & entry_flag::extra_link)) return std::nullopt;
    if (e.flags & entry_flag::synthetic) return e.parent == no_id ? DirId{0} : orphan_dir;
    if (e.record == root_record) return DirId{0};
    return records_[e.record].size_low;
}

std::optional<DirId> FileIndex::parent_of(EntryId id) const {
    if (id >= entries_.size() || entries_[id].parent == no_id) return std::nullopt;
    return entries_[id].parent;
}

FileInfo FileIndex::info(EntryId id) const {
    FileInfo out;
    if (id >= entries_.size()) return out;
    const auto& e = entries_[id];
    const auto& r = records_[e.record];
    out.id = id;
    out.name = name_of(e);
    out.is_directory = (e.flags & entry_flag::directory) != 0;
    out.extra_link = (e.flags & entry_flag::extra_link) != 0;
    out.modified = r.modified;
    out.record_flags = r.flags;
    if (const auto d = dir_of(id)) {
        out.size = dirs_[*d].size;
        out.allocated = dirs_[*d].allocated;
        out.files = dirs_[*d].files;
    } else if (!out.is_directory) {
        out.size = r.size();
        out.allocated = allocated_of(r);
    }
    return out;
}

FileInfo FileIndex::dir_info(DirId dir) const {
    return dir < dirs_.size() ? info(dirs_[dir].entry) : FileInfo{};
}

std::string FileIndex::join_path(std::vector<std::string_view>& parts) const {
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!out.empty() && out.back() != '\\') out += '\\';
        out += *it;
    }
    if (out.size() == 2 && out[1] == ':') out += '\\';  // the root alone: "C:\"
    return out;
}

std::string FileIndex::path(EntryId id) const {
    if (id >= entries_.size()) return {};
    std::vector<std::string_view> parts;
    EntryId current = id;
    for (std::size_t depth = 0; depth < max_depth; ++depth) {
        const auto& e = entries_[current];
        parts.push_back(name_of(e));
        if (e.parent == no_id || dirs_[e.parent].entry == no_id) break;
        current = dirs_[e.parent].entry;
    }
    return join_path(parts);
}

std::string FileIndex::dir_path(DirId dir) const {
    return dir < dirs_.size() && dirs_[dir].entry != no_id ? path(dirs_[dir].entry) : std::string{};
}

std::optional<DirId> FileIndex::find_dir(std::string_view text) const {
    if (dirs_.empty()) return std::nullopt;
    DirId current = 0;
    bool first = true;
    while (!text.empty()) {
        const auto cut = text.find_first_of("\\/");
        const auto part = text.substr(0, cut);
        text = cut == std::string_view::npos ? std::string_view{} : text.substr(cut + 1);
        if (part.empty()) continue;
        if (first) {
            first = false;
            if (iequals(part, drive_)) continue;  // "C:" names the root
        }
        const auto& d = dirs_[current];
        std::optional<DirId> found;
        for (std::uint32_t c = d.first_child; c < d.first_child + d.child_count; ++c) {
            const EntryId i = children_[c];
            if (iequals(name_of(entries_[i]), part)) {
                if (const auto slot = dir_of(i)) {
                    found = slot;
                    break;
                }
            }
        }
        if (!found) return std::nullopt;
        current = *found;
    }
    return current;
}

bool FileIndex::inside(DirId parent, DirId scope) const {
    if (scope == 0) return true;
    if (parent >= dirs_.size() || scope >= dirs_.size()) return false;
    const auto p = dirs_[parent].pre;
    return p != no_id && p >= dirs_[scope].pre && p <= dirs_[scope].last;
}

std::vector<EntryId> FileIndex::children(DirId dir, std::size_t limit) const {
    std::vector<EntryId> out;
    if (dir >= dirs_.size()) return out;
    const auto& d = dirs_[dir];
    for (std::uint32_t c = d.first_child; c < d.first_child + d.child_count; ++c) {
        const EntryId i = children_[c];
        const auto& e = entries_[i];
        if ((e.flags & entry_flag::synthetic) && dirs_[orphan_dir].child_count == 0) continue;  // empty <orphaned>
        out.push_back(i);
    }
    auto bigger = [&](EntryId a, EntryId b) {
        const auto x = info(a), y = info(b);
        return x.allocated != y.allocated ? x.allocated > y.allocated : iless(x.name, y.name);
    };
    if (out.size() > limit) {
        std::partial_sort(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(limit), out.end(), bigger);
        out.resize(limit);
    } else {
        std::sort(out.begin(), out.end(), bigger);
    }
    return out;
}

std::vector<EntryId> FileIndex::biggest_files(DirId scope, std::size_t limit) const {
    // Min-heap of the `limit` biggest seen so far: O(n log limit).
    auto smaller = [&](EntryId a, EntryId b) {
        return allocated_of(records_[entries_[a].record]) > allocated_of(records_[entries_[b].record]);
    };
    std::priority_queue<EntryId, std::vector<EntryId>, decltype(smaller)> heap(smaller);
    if (limit == 0) return {};
    for (EntryId i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        if ((e.flags & (entry_flag::directory | entry_flag::extra_link)) || !inside(e.parent, scope)) continue;
        if (heap.size() < limit) {
            heap.push(i);
        } else if (allocated_of(records_[e.record]) > allocated_of(records_[entries_[heap.top()].record])) {
            heap.pop();
            heap.push(i);
        }
    }
    std::vector<EntryId> out;
    while (!heap.empty()) {
        out.push_back(heap.top());
        heap.pop();
    }
    std::reverse(out.begin(), out.end());
    return out;
}

namespace {

std::vector<TypeTotal> sorted_totals(std::unordered_map<std::string, TypeTotal>& map, std::size_t limit) {
    std::vector<TypeTotal> out;
    out.reserve(map.size());
    for (auto& [_, t] : map) out.push_back(std::move(t));
    std::sort(out.begin(), out.end(), [](const TypeTotal& a, const TypeTotal& b) {
        return a.allocated != b.allocated ? a.allocated > b.allocated : a.key < b.key;
    });
    if (out.size() > limit) out.resize(limit);
    return out;
}

}  // namespace

std::unordered_map<std::string, TypeTotal> FileIndex::totals_by_extension(DirId scope) const {
    std::unordered_map<std::string, TypeTotal> map;
    std::string key;  // reused: no allocation per file
    for (const auto& e : entries_) {
        if ((e.flags & (entry_flag::directory | entry_flag::extra_link)) || !inside(e.parent, scope)) continue;
        const auto ext = extension_of(name_of(e));
        if (ext.size() > 16) {
            key = "(long)";
        } else {
            key.assign(ext);
            for (auto& c : key) c = lower(c);
        }
        auto it = map.find(key);
        if (it == map.end()) it = map.emplace(key, TypeTotal{key, 0, 0, 0}).first;
        const auto& r = records_[e.record];
        it->second.size += r.size();
        it->second.allocated += allocated_of(r);
        it->second.files += 1;
    }
    return map;
}

std::vector<TypeTotal> FileIndex::space_by_category(DirId scope) const {
    std::unordered_map<std::string, TypeTotal> map;
    for (const auto& [ext, t] : totals_by_extension(scope)) {
        const auto category = std::string(ext == "(long)" ? std::string_view{"Other"} : category_of(ext));
        auto& c = map[category];
        c.key = category;
        c.size += t.size;
        c.allocated += t.allocated;
        c.files += t.files;
    }
    return sorted_totals(map, map.size());
}

std::vector<TypeTotal> FileIndex::space_by_extension(DirId scope, std::size_t limit) const {
    auto map = totals_by_extension(scope);
    if (const auto none = map.find(""); none != map.end()) {
        auto t = std::move(none->second);
        map.erase(none);
        t.key = "(none)";
        map.emplace(t.key, std::move(t));
    }
    return sorted_totals(map, limit);
}

SearchResult FileIndex::search(const SearchQuery& q, std::stop_token stop) const {
    SearchResult result;
    const auto needle = lowered(q.text);
    const auto want_ext = lowered(q.extension);
    std::vector<EntryId> matches;
    for (EntryId i = 0; i < entries_.size(); ++i) {
        if ((i & 0xFFFF) == 0 && stop.stop_requested()) {
            result.cancelled = true;
            return result;
        }
        const auto& e = entries_[i];
        if (e.flags & entry_flag::synthetic) continue;
        const bool is_dir = (e.flags & entry_flag::directory) != 0;
        if ((q.kind == SearchKind::files && is_dir) || (q.kind == SearchKind::folders && !is_dir)) continue;
        if (q.inside && !inside(e.parent, *q.inside)) continue;
        const auto name = name_of(e);
        if (!icontains(name, needle)) continue;
        if (!want_ext.empty() && !iequals(extension_of(name), want_ext)) continue;
        if (q.modified_after != 0 || q.modified_before != 0) {
            const auto modified = records_[e.record].modified;
            if (q.modified_after != 0 && modified < q.modified_after) continue;
            if (q.modified_before != 0 && modified >= q.modified_before) continue;
        }
        if (q.min_size != 0 || q.max_size != ~0ull) {
            const auto size = is_dir ? info(i).size : records_[e.record].size();
            if (size < q.min_size || size > q.max_size) continue;
        }
        matches.push_back(i);
    }
    result.total = matches.size();

    std::function<bool(EntryId, EntryId)> before;
    switch (q.sort) {
        case SortBy::name:
            before = [&](EntryId a, EntryId b) { return iless(name_of(entries_[a]), name_of(entries_[b])); };
            break;
        case SortBy::size:
            before = [&](EntryId a, EntryId b) { return info(a).size < info(b).size; };
            break;
        case SortBy::modified:
            before = [&](EntryId a, EntryId b) {
                return records_[entries_[a].record].modified < records_[entries_[b].record].modified;
            };
            break;
    }
    auto order = [&](EntryId a, EntryId b) {
        const bool ab = before(a, b), ba = before(b, a);
        if (ab != ba) return q.descending ? ba : ab;
        return a < b;  // ties: stable, repeatable paging
    };
    const auto end = std::min(matches.size(), q.offset + q.limit);
    if (q.offset >= matches.size()) return result;
    std::partial_sort(matches.begin(), matches.begin() + static_cast<std::ptrdiff_t>(end), matches.end(), order);
    result.entries.assign(matches.begin() + static_cast<std::ptrdiff_t>(q.offset),
                          matches.begin() + static_cast<std::ptrdiff_t>(end));
    return result;
}

}  // namespace pc
