#pragma once

#include "core/mft_parser.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace pc {

struct JournalCursor {
    std::uint64_t volume = 0;
    std::uint64_t journal = 0;
    std::int64_t next = 0;
    bool operator==(const JournalCursor&) const = default;
};

struct JournalRange {
    JournalCursor end;
    std::int64_t first = 0;
    std::int64_t lowest_valid = 0;

    bool contains(const JournalCursor& saved) const;
};

struct JournalBatch {
    std::int64_t next = 0;
    // Distinct MFT slots changed in this read. The current record for each slot is read from NTFS
    // so the whole set of hard-link names and both sizes come from the same source as a full scan.
    std::vector<std::uint32_t> slots;
};

constexpr std::size_t journal_buffer_bytes = 64 * 1024;

// The NTFS reader requests V2 records exclusively. Fail the entire batch on bad data.
std::optional<JournalBatch> decode_journal_batch(std::int64_t start, std::span<const std::byte> bytes);

struct IndexedName {
    FileRef parent;
    std::string name;
};

struct IndexUpdate {
    std::uint32_t slot = 0;
    // Missing name(s) means the slot is vacant or has no indexable link.
    std::uint16_t sequence = 0;
    bool directory = false;
    std::uint8_t flags = 0;
    std::uint32_t modified = 0;
    std::uint64_t size = 0;
    std::uint64_t allocated = 0;
    std::vector<IndexedName> names;
};

class ChangeJournal {
public:
    virtual ~ChangeJournal() = default;
    virtual std::optional<JournalRange> range() = 0;
    // When waiting, return upon a change or cancellation. A null result requires rechecking
    // the journal/cache before using the cursor again.
    virtual std::optional<JournalBatch> read(JournalCursor cursor, bool wait, std::stop_token stop) = 0;
    // A vacant slot is an update with no names. A null result means the state could not be read.
    virtual std::optional<IndexUpdate> record(std::uint32_t slot) = 0;
};

}  // namespace pc
