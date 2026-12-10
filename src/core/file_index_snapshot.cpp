#include "core/file_index_snapshot.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>

namespace pc {
namespace {

static_assert(std::endian::native == std::endian::little);
constexpr std::uint64_t signature = 0x31584449434e4150ull;  // PANCIDX1
enum Field { magic, generation, volume, journal, cursor, drive, cluster, names, records,
             entries, children, dirs, preorder, sequences, header_fields };
using Header = std::array<std::uint64_t, header_fields>;

struct Checksum {
    std::uint64_t value = 14695981039346656037ull;

    void add(std::span<const std::byte> bytes) {
        for (const std::byte b : bytes) {
            value ^= std::to_integer<unsigned char>(b);
            value *= 1099511628211ull;
        }
    }
};

class Writer {
public:
    Writer(std::ostream& out, std::size_t cap) : out_(out), remaining_(cap) {}

    bool bytes(std::span<const std::byte> data) {
        if (data.size() > remaining_) return false;
        remaining_ -= data.size();
        out_.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        return out_.good();
    }

    bool region(std::span<const std::byte> data, Checksum& sum, std::stop_token stop,
                const FileIndexSnapshot::Compress& compress = {}) {
        while (!data.empty() && !stop.stop_requested()) {
            const auto chunk = data.first(std::min(data.size(), FileIndexSnapshot::block_bytes));
            sum.add(chunk);
            if (compress) {
                const auto packed = compress(chunk);
                const bool smaller = !packed.empty() && packed.size() < chunk.size();
                const auto payload = smaller ? std::span<const std::byte>(packed) : chunk;
                const std::uint32_t stored = static_cast<std::uint32_t>(payload.size());
                if (!bytes(std::as_bytes(std::span(&stored, 1))) || !bytes(payload)) return false;
            } else if (!bytes(chunk)) {
                return false;
            }
            data = data.subspan(chunk.size());
        }
        return data.empty() && !stop.stop_requested();
    }

private:
    std::ostream& out_;
    std::size_t remaining_;
};

std::span<const std::byte> take(std::span<const std::byte>& bytes, std::size_t count) {
    if (count > bytes.size()) return {};
    const auto head = bytes.first(count);
    bytes = bytes.subspan(count);
    return head;
}

template<class T>
bool read_value(std::span<const std::byte>& bytes, T& value) {
    const auto head = take(bytes, sizeof(T));
    if (head.empty()) return false;
    std::memcpy(&value, head.data(), sizeof(T));
    return true;
}

bool read_region(std::span<const std::byte>& data, std::span<std::byte> table, Checksum& sum,
                 const FileIndexSnapshot::Decompress& decompress, std::stop_token stop) {
    while (!table.empty() && !stop.stop_requested()) {
        const auto block = table.first(std::min(table.size(), FileIndexSnapshot::block_bytes));
        std::uint32_t count = 0;
        if (!read_value(data, count) || count == 0 || count > block.size()) return false;
        const auto packed = take(data, count);
        if (packed.empty()) return false;
        if (count == block.size()) {
            std::memcpy(block.data(), packed.data(), count);
        } else if (!decompress || !decompress(packed, block)) {
            return false;
        }
        sum.add(block);
        table = table.subspan(block.size());
    }
    return table.empty() && !stop.stop_requested();
}

}  // namespace

bool FileIndexSnapshot::write(std::ostream& out, const FileIndex& ix, IndexCheckpoint cp,
                               const Compress& compress, std::stop_token stop, std::size_t cap) {
    if (ix.drive_.size() != 2 || ix.drive_[1] != ':' || !ix.live_links_.empty() ||
        cp.generation <= 0 || cp.cursor.next < 0) return false;

    const Header header{signature, static_cast<std::uint64_t>(cp.generation), cp.cursor.volume,
                        cp.cursor.journal, static_cast<std::uint64_t>(cp.cursor.next),
                        static_cast<unsigned char>(ix.drive_[0]), ix.cluster_bytes_, ix.base_names().size(),
                        ix.records_.size(), ix.entries_.size(), ix.children_.size(), ix.dirs_.size(),
                        ix.dir_by_pre_.size(), ix.sequences_.size()};
    Writer writer(out, std::min(cap, max_bytes));
    Checksum sum;
    const Compress table_encoding = compress ? compress : Compress([](auto) { return std::vector<std::byte>{}; });
    return writer.region(std::as_bytes(std::span(header)), sum, stop) &&
           writer.region(std::as_bytes(ix.base_names()), sum, stop) &&
           writer.region(std::as_bytes(std::span(ix.records_)), sum, stop, table_encoding) &&
           writer.region(std::as_bytes(std::span(ix.entries_)), sum, stop, table_encoding) &&
           writer.region(std::as_bytes(std::span(ix.children_)), sum, stop, table_encoding) &&
           writer.region(std::as_bytes(std::span(ix.dirs_)), sum, stop, table_encoding) &&
           writer.region(std::as_bytes(std::span(ix.dir_by_pre_)), sum, stop, table_encoding) &&
           writer.region(std::as_bytes(std::span(ix.sequences_)), sum, stop, table_encoding) &&
           writer.bytes(std::as_bytes(std::span(&sum.value, 1)));
}

std::optional<FileIndex> FileIndexSnapshot::open(std::span<const std::byte> bytes,
                                                  std::shared_ptr<const void> mapping, IndexCheckpoint cp,
                                                  std::uint64_t memory_limit, const Decompress& decompress,
                                                  std::stop_token stop) {
    Header h{};
    if (!mapping || bytes.size() > max_bytes || cp.generation <= 0 || cp.cursor.next < 0 ||
        !read_value(bytes, h) || h[magic] != signature ||
        h[generation] != static_cast<std::uint64_t>(cp.generation) || h[volume] != cp.cursor.volume ||
        h[journal] != cp.cursor.journal || h[cursor] != static_cast<std::uint64_t>(cp.cursor.next) ||
        h[drive] < 'A' || h[drive] > 'Z' ||
        h[cluster] < 512 || h[cluster] > 2 * 1024 * 1024 ||
        h[names] == 0 || h[names] > bytes.size() || h[entries] < 2 || h[records] < 6 ||
        h[dirs] < 2 || h[dirs] > h[entries] || h[children] != h[entries] - 1 ||
        h[preorder] > h[dirs] || h[sequences] != h[records]) {
        return std::nullopt;
    }

    // Bound all counts before multiplying, reserving or decompressing.
    for (int i = records; i < header_fields; ++i) {
        if (h[i] >= no_id) return std::nullopt;
    }
    const auto needed = h[records] * sizeof(FileIndex::Record) + h[entries] * sizeof(FileIndex::Entry) +
                        h[children] * sizeof(EntryId) + h[dirs] * sizeof(FileIndex::Dir) +
                        h[preorder] * sizeof(DirId) + h[sequences] * sizeof(std::uint16_t);
    if (needed > memory_limit) return std::nullopt;
    FileIndex index;
    index.drive_ = {static_cast<char>(h[drive]), ':'};
    index.cluster_bytes_ = static_cast<std::uint32_t>(h[cluster]);
    index.base_entry_count_ = static_cast<std::size_t>(h[entries]);
    const auto arena = take(bytes, static_cast<std::size_t>(h[names]));
    index.mapped_names_ = {reinterpret_cast<const char*>(arena.data()), arena.size()};
    index.name_mapping_ = std::move(mapping);

    Checksum sum;
    sum.add(std::as_bytes(std::span(h)));
    auto pending = arena;
    while (!pending.empty() && !stop.stop_requested()) {
        const auto chunk = pending.first(std::min(pending.size(), block_bytes));
        sum.add(chunk);
        pending = pending.subspan(chunk.size());
    }
    const auto read_table = [&](auto& table, Field field) {
        if (stop.stop_requested()) return false;
        table.resize(static_cast<std::size_t>(h[field]));
        return read_region(bytes, std::as_writable_bytes(std::span(table)), sum, decompress, stop);
    };
    if (!read_table(index.records_, records) || !read_table(index.entries_, entries) ||
        !read_table(index.children_, children) || !read_table(index.dirs_, dirs) ||
        !read_table(index.dir_by_pre_, preorder) || !read_table(index.sequences_, sequences)) return std::nullopt;

    std::uint64_t expected = 0;
    if (!read_value(bytes, expected) || expected != sum.value || !bytes.empty()) return std::nullopt;

    // Check cross references before any query can follow them.
    for (const auto& entry : index.entries_) {
        if (entry.record >= h[records] || (entry.parent != no_id && entry.parent >= h[dirs]) ||
            entry.name_offset > h[names] || entry.name_length > h[names] - entry.name_offset ||
            ((entry.flags & entry_flag::directory) && !(entry.flags & entry_flag::synthetic) &&
             index.records_[entry.record].size_low >= h[dirs])) return std::nullopt;
    }
    for (const auto& dir : index.dirs_) {
        if ((dir.entry != no_id && dir.entry >= h[entries]) ||
            std::uint64_t{dir.first_child} + dir.child_count > h[children] ||
            (dir.pre != no_id && (dir.pre > dir.last || dir.last >= h[preorder]))) return std::nullopt;
    }
    for (const auto id : index.children_) if (id >= h[entries]) return std::nullopt;
    for (const auto id : index.dir_by_pre_) if (id >= h[dirs]) return std::nullopt;
    return index;
}

}  // namespace pc
