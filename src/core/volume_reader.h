#pragma once

// What the MFT scan needs from a drive. The Windows version opens the volume read-only
// (src/platform/windows_volume.cpp); tests use an in-memory fake disk.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pc {

struct VolumeGeometry {
    std::uint32_t bytes_per_sector = 512;
    std::uint32_t bytes_per_cluster = 4096;
    std::uint32_t bytes_per_record = 1024;  // one MFT file record
    std::uint64_t mft_valid_bytes = 0;      // how much of the MFT holds records (the rest is unused)
};

// One piece of the MFT on disk, in MFT order. The MFT can be split into many pieces.
struct DiskExtent {
    static constexpr std::uint64_t hole = ~0ull;  // no clusters on disk for this piece (skipped)
    std::uint64_t first_cluster = 0;
    std::uint64_t clusters = 0;
};

class VolumeReader {
public:
    virtual ~VolumeReader() = default;
    virtual std::optional<VolumeGeometry> geometry() = 0;
    virtual std::optional<std::vector<DiskExtent>> mft_extents() = 0;
    // Read exactly out.size() bytes at a byte offset on the volume. Offset and size are multiples
    // of the sector size. False on any error.
    virtual bool read(std::uint64_t offset, std::span<std::byte> out) = 0;
    // Why the last call failed, in plain words.
    virtual std::string last_error() const = 0;
};

}  // namespace pc
