#pragma once

// Reads every MFT record of a volume, piece by piece, and builds the file index.
// Two passes: the first only counts (records in use, names, name bytes, folders), so the scan can
// refuse before building if the list won't fit in memory, and the build can reserve exactly.
// Read-only: it only calls VolumeReader::read.

#include "core/file_index.h"
#include "core/volume_reader.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>

namespace pc {

struct ScanProgress {
    std::uint64_t records_done = 0;
    std::uint64_t records_total = 0;
};

struct ScanStats {
    std::uint64_t records_total = 0;      // record slots in the MFT's valid part
    std::uint64_t records_in_use = 0;
    std::uint64_t damaged = 0;            // failed the fixup check or the parser's bounds checks
    std::uint64_t extension_records = 0;  // extra records belonging to a big or many-named file
    std::uint64_t extents = 0;            // pieces the MFT is split into
    std::uint64_t bytes_read = 0;       // both passes
    IndexSizes counted;                 // from the counting pass
    std::uint64_t peak_estimate = 0;    // bytes the build was expected to need at most
    double read_seconds = 0;
    double parse_seconds = 0;  // includes building the index
};

struct ScanOptions {
    std::string drive = "C:";
    std::size_t chunk_bytes = 1 << 20;     // one read; rounded down to whole records
    std::uint64_t max_index_bytes = ~0ull;  // refuse after counting if the build would need more
};

struct ScanOutcome {
    std::optional<FileIndex> index;  // set on success
    ScanStats stats;
    bool cancelled = false;
    std::string error;  // plain words; empty on success or cancel
};

ScanOutcome scan_mft(VolumeReader& volume, const ScanOptions& options, std::stop_token stop,
                     const std::function<void(const ScanProgress&)>& progress = {});

}  // namespace pc
