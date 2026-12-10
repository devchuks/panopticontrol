#include "core/mft_scan.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <new>

namespace pc {
namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

bool power_of_two(std::uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// Raw volume reads without the file cache need a sector-aligned buffer; 4 KiB covers every sector size.
struct AlignedBuffer {
    static constexpr std::align_val_t alignment{4096};
    explicit AlignedBuffer(std::size_t n) : size(n), data(static_cast<std::byte*>(::operator new(n, alignment))) {}
    ~AlignedBuffer() { ::operator delete(data, alignment); }
    AlignedBuffer(const AlignedBuffer&) = delete;
    AlignedBuffer& operator=(const AlignedBuffer&) = delete;
    std::size_t size;
    std::byte* data;
};

std::string mb(std::uint64_t bytes) { return std::to_string((bytes + (1 << 20) - 1) >> 20) + " MB"; }

}  // namespace

ScanOutcome scan_mft(VolumeReader& volume, const ScanOptions& options, std::stop_token stop,
                     const std::function<void(const ScanProgress&)>& progress) {
    ScanOutcome out;
    auto& stats = out.stats;

    const auto geo = volume.geometry();
    if (!geo) {
        out.error = "Could not read the drive's layout: " + volume.last_error();
        return out;
    }
    const std::uint32_t record_bytes = geo->bytes_per_record;
    if (!power_of_two(record_bytes) || record_bytes < 512 || record_bytes > 65536 ||
        !power_of_two(geo->bytes_per_sector) || !power_of_two(geo->bytes_per_cluster) ||
        geo->bytes_per_cluster < record_bytes || geo->bytes_per_cluster < geo->bytes_per_sector) {
        out.error = "This drive's layout is not supported (record " + std::to_string(record_bytes) +
                    " bytes, cluster " + std::to_string(geo->bytes_per_cluster) + " bytes).";
        return out;
    }
    const auto extents = volume.mft_extents();
    if (!extents) {
        out.error = "Could not find where the file table is stored: " + volume.last_error();
        return out;
    }
    stats.extents = extents->size();

    std::uint64_t extent_records = 0;
    for (const auto& e : *extents) extent_records += e.clusters * geo->bytes_per_cluster / record_bytes;
    const std::uint64_t total = std::min<std::uint64_t>(geo->mft_valid_bytes / record_bytes, extent_records);
    stats.records_total = total;

    const std::size_t step = std::max<std::size_t>(record_bytes, geo->bytes_per_sector);
    const std::size_t chunk = std::max(step, options.chunk_bytes / step * step);
    AlignedBuffer buffer(chunk);
    ParsedRecord parsed;
    ScanProgress p{0, total * 2};

    // Calls visit(record_number) for every record that parsed, in MFT order. False on a read
    // error or cancel (out says which).
    auto pass = [&](int number, const auto& visit) -> bool {
        std::uint64_t record_number = 0;
        for (const auto& extent : *extents) {
            const std::uint64_t extent_bytes = extent.clusters * geo->bytes_per_cluster;
            if (extent.first_cluster == DiskExtent::hole) {
                record_number += extent_bytes / record_bytes;
                continue;
            }
            const std::uint64_t start = extent.first_cluster * geo->bytes_per_cluster;
            for (std::uint64_t done = 0; done < extent_bytes && record_number < total;) {
                if (stop.stop_requested()) {
                    out.cancelled = true;
                    return false;
                }
                const std::uint64_t records_left = total - record_number;
                const std::size_t n = static_cast<std::size_t>(
                    std::min<std::uint64_t>({chunk, extent_bytes - done, records_left * record_bytes}));
                const std::size_t read_n = (n + step - 1) / step * step;  // whole sectors
                auto t0 = Clock::now();
                if (!volume.read(start + done, {buffer.data, read_n})) {
                    out.error = "Reading the file table failed: " + volume.last_error();
                    return false;
                }
                stats.read_seconds += seconds_since(t0);
                stats.bytes_read += read_n;

                t0 = Clock::now();
                for (std::size_t off = 0; off + record_bytes <= n; off += record_bytes, ++record_number) {
                    std::span<std::byte> rec{buffer.data + off, record_bytes};
                    if (std::to_integer<char>(rec[0]) != 'F') continue;  // never used (zeros) or not a record
                    if (!restore_mft_record(rec) || !parse_file_record(rec, parsed)) {
                        if (number == 2) ++stats.damaged;
                        continue;
                    }
                    visit(record_number);
                }
                stats.parse_seconds += seconds_since(t0);
                done += n;
                p.records_done = (number - 1) * total + record_number;
                if (progress) progress(p);
            }
        }
        return true;
    };

    // Pass 1: count, then decide whether it fits.
    IndexSizes sizes;
    sizes.slots = total;
    if (!pass(1, [&](std::uint64_t) { FileIndexBuilder::count(parsed, sizes); })) return out;
    stats.counted = sizes;
    stats.peak_estimate = FileIndexBuilder::peak_bytes(sizes);
    if (stats.peak_estimate > options.max_index_bytes) {
        out.error = "The file list would need about " + mb(stats.peak_estimate) + " of memory for " +
                    std::to_string(sizes.names) + " names, more than the " + mb(options.max_index_bytes) +
                    " the app may use for it. Nothing was kept.";
        return out;
    }

    // Pass 2: build.
    FileIndexBuilder builder(options.drive, geo->bytes_per_cluster, sizes);
    if (!pass(2, [&](std::uint64_t record_number) {
            if (!parsed.in_use) return;
            ++stats.records_in_use;
            if (parsed.base.record != 0) ++stats.extension_records;
            builder.add(record_number, parsed);
        })) {
        return out;
    }

    const auto t0 = Clock::now();
    out.index = builder.finish();
    stats.parse_seconds += seconds_since(t0);
    return out;
}

}  // namespace pc
