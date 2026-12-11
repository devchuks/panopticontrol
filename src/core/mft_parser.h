#pragma once

// Reads NTFS file records (the entries of the Master File Table) from raw bytes.
// Pure code: no Windows calls, so it builds and is tested on Ubuntu too.
// Format reference: Microsoft's NTFS structures (FILE record header, attribute headers,
// $STANDARD_INFORMATION, $FILE_NAME, $DATA). WinDirStat (GPL) was read for behaviour only.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace pc {

// Check the update-sequence markers in an NTFS 3 file record and restore the protected bytes.
// The supplied buffer is changed only if every check succeeds.
bool restore_mft_record(std::span<std::byte> record) noexcept;

// A file reference: 48-bit record number + 16-bit sequence number (bumped when a record is reused).
struct FileRef {
    std::uint64_t record = 0;
    std::uint16_t sequence = 0;
    static FileRef from(std::uint64_t raw) noexcept {
        return {raw & 0x0000'FFFF'FFFF'FFFFull, static_cast<std::uint16_t>(raw >> 48)};
    }
};

enum class NameSpace : std::uint8_t { posix = 0, win32 = 1, dos = 2, win32_and_dos = 3 };

struct ParsedName {
    FileRef parent;
    std::u16string_view name;  // points into the record buffer: use it before the buffer changes
    NameSpace space = NameSpace::win32;
};

// Windows file attribute bits we keep (same values as FILE_ATTRIBUTE_*).
namespace attr {
constexpr std::uint32_t readonly = 0x1, hidden = 0x2, system = 0x4, directory = 0x10,
                        reparse_point = 0x400, compressed = 0x800, encrypted = 0x4000,
                        sparse = 0x200;
}

// Everything the file index needs from one record. Fields are "present" only when the record
// held that attribute: an extension record usually carries just a $DATA piece or extra names.
struct ParsedRecord {
    bool in_use = false;
    bool is_directory = false;
    std::uint16_t sequence = 0;
    FileRef base;               // record number 0: this is a base record; otherwise an extension of `base`
    bool has_standard_info = false;
    std::uint32_t attributes = 0;      // from $STANDARD_INFORMATION
    std::uint64_t modified = 0;        // FILETIME (100 ns since 1601), from $STANDARD_INFORMATION
    bool has_data = false;             // the unnamed $DATA stream's first piece was here
    std::uint64_t data_size = 0;       // logical size
    std::uint64_t data_allocated = 0;  // on disk: allocated, or compressed size if compressed/sparse; 0 if resident
    bool has_wof = false;              // Windows' own file compression (named stream "WofCompressedData")
    std::uint64_t wof_allocated = 0;
    std::vector<ParsedName> names;     // every $FILE_NAME, DOS-only names included (the index skips them)
    // From $ATTRIBUTE_LIST: records holding this file's other attributes (may include this record).
    // A full scan doesn't need it (it reads every record); re-reading one file does.
    std::vector<std::uint64_t> attribute_records;
    bool attribute_list_elsewhere = false;  // the list itself is stored outside the record (rare)
};

// Parse a record whose fixups were already restored. Returns false if the record is damaged
// (bad signature, sizes or attribute bounds); `out` is then unspecified. Records that are not in
// use return true with in_use == false and nothing else filled in.
bool parse_file_record(std::span<const std::byte> record, ParsedRecord& out);

// Attribute type codes.
namespace attr_type {
constexpr std::uint32_t standard_information = 0x10, attribute_list = 0x20, file_name = 0x30,
                        data = 0x80, end = 0xFFFF'FFFF;
}

}  // namespace pc
