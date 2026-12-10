#pragma once

#include "core/file_index.h"

#include <functional>
#include <istream>
#include <memory>
#include <ostream>

namespace pc {

struct IndexCheckpoint {
    std::int64_t generation = 0;
    JournalCursor cursor;
    bool operator==(const IndexCheckpoint&) const = default;
};

class FileIndexSnapshot {
public:
    static constexpr std::size_t max_bytes = 100 * 1024 * 1024;
    static constexpr std::size_t block_bytes = 1024 * 1024;
    using Compress = std::function<std::vector<std::byte>(std::span<const std::byte>)>;
    using Decompress = std::function<bool(std::span<const std::byte>, std::span<std::byte>)>;

    // Write a fresh MFT snapshot. An existing generation must be invalidated before overwriting it.
    static bool write(std::ostream& out, const FileIndex& index, IndexCheckpoint checkpoint,
                      const Compress& compress = {}, std::stop_token stop = {},
                      std::size_t cap = max_bytes);

    // Only the name arena aliases the mapping. The remaining tables are read in bounded blocks.
    static std::optional<FileIndex> open(std::span<const std::byte> bytes,
                                         std::shared_ptr<const void> mapping, IndexCheckpoint checkpoint,
                                         std::uint64_t memory_limit, const Decompress& decompress = {},
                                         std::stop_token stop = {});
};

}  // namespace pc
