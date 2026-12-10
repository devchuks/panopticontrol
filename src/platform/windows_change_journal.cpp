#include "platform/windows_change_journal.h"

#include "core/file_index.h"

#include <winioctl.h>

#include <chrono>
#include <cstddef>
#include <deque>
#include <thread>

namespace pc::platform {

WindowsChangeJournal::WindowsChangeJournal(char drive_letter) : letter_(drive_letter) {}

void WindowsChangeJournal::fail(const char* what) {
    const DWORD code = GetLastError();
    error_ = std::string(what) + (code == ERROR_ACCESS_DENIED ? ": access denied (needs administrator)"
                                                              : ": error " + std::to_string(code));
}

bool WindowsChangeJournal::open() {
    if (volume_) return true;
    const std::wstring device = std::wstring(L"\\\\.\\") + static_cast<wchar_t>(letter_) + L":";
    volume_.reset(CreateFileW(device.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr));
    if (!volume_) {
        fail("opening the drive");
        return false;
    }
    NTFS_VOLUME_DATA_BUFFER data{};
    DWORD returned = 0;
    if (!DeviceIoControl(volume_.get(), FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &data, sizeof data, &returned,
                         nullptr)) {
        fail("reading the drive's layout");
        volume_.reset();
        return false;
    }
    serial_ = static_cast<std::uint64_t>(data.VolumeSerialNumber.QuadPart);
    record_bytes_ = data.BytesPerFileRecordSegment;
    return true;
}

std::optional<JournalRange> WindowsChangeJournal::range() {
    if (!open()) return std::nullopt;
    USN_JOURNAL_DATA_V0 data{};
    DWORD returned = 0;
    if (!DeviceIoControl(volume_.get(), FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &data, sizeof data, &returned,
                         nullptr)) {
        fail("querying the change journal");  // e.g. no journal on this drive: we never create one
        return std::nullopt;
    }
    JournalRange r;
    r.end = {serial_, data.UsnJournalID, data.NextUsn};
    r.first = data.FirstUsn;
    r.lowest_valid = data.LowestValidUsn;
    return r;
}

std::optional<JournalBatch> WindowsChangeJournal::read(JournalCursor cursor, bool wait, std::stop_token stop) {
    if (!open()) return std::nullopt;
    if (cursor.volume != serial_) {
        error_ = "the drive changed";
        return std::nullopt;
    }
    READ_USN_JOURNAL_DATA_V1 in{};
    in.StartUsn = cursor.next;
    in.ReasonMask = 0xFFFF'FFFF;
    in.ReturnOnlyOnClose = FALSE;
    in.Timeout = 0;
    in.BytesToWaitFor = 0;  // never block: the caller polls
    in.UsnJournalID = cursor.journal;
    in.MinMajorVersion = 2;
    in.MaxMajorVersion = 2;
    std::vector<std::byte> out(journal_buffer_bytes);
    DWORD returned = 0;
    if (!DeviceIoControl(volume_.get(), FSCTL_READ_USN_JOURNAL, &in, sizeof in, out.data(),
                         static_cast<DWORD>(out.size()), &returned, nullptr)) {
        fail("reading the change journal");  // journal replaced, wrapped past us, or deleted
        return std::nullopt;
    }
    auto batch = decode_journal_batch(cursor.next, std::span(out.data(), returned));
    if (!batch) {
        error_ = "the change journal returned records this app can't read";
        return std::nullopt;
    }
    if (wait && batch->slots.empty() && batch->next == cursor.next) {
        for (int i = 0; i < 10 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return batch;
}

std::optional<std::vector<std::byte>> WindowsChangeJournal::raw_record(std::uint64_t number, bool& vacant) {
    vacant = false;
    NTFS_FILE_RECORD_INPUT_BUFFER in{};
    in.FileReferenceNumber.QuadPart = static_cast<LONGLONG>(number);
    std::vector<std::byte> out(sizeof(NTFS_FILE_RECORD_OUTPUT_BUFFER) + record_bytes_);
    DWORD returned = 0;
    if (!DeviceIoControl(volume_.get(), FSCTL_GET_NTFS_FILE_RECORD, &in, sizeof in, out.data(),
                         static_cast<DWORD>(out.size()), &returned, nullptr)) {
        fail("reading a file record");
        return std::nullopt;
    }
    const auto* header = reinterpret_cast<const NTFS_FILE_RECORD_OUTPUT_BUFFER*>(out.data());
    // Windows returns the nearest earlier record in use when this one isn't.
    if ((static_cast<std::uint64_t>(header->FileReferenceNumber.QuadPart) & 0xFFFF'FFFF'FFFFull) != number) {
        vacant = true;
        return std::vector<std::byte>{};
    }
    const std::size_t length = std::min<std::size_t>(header->FileRecordLength, record_bytes_);
    const auto* start = out.data() + offsetof(NTFS_FILE_RECORD_OUTPUT_BUFFER, FileRecordBuffer);
    std::vector<std::byte> record(start, start + length);
    // Some Windows versions hand back the record with its sector fix-ups still in place.
    std::vector<std::byte> restored = record;
    if (restore_mft_record(restored)) return restored;
    return record;
}

std::optional<IndexUpdate> WindowsChangeJournal::record(std::uint32_t slot) {
    if (!open()) return std::nullopt;
    bool vacant = false;
    auto bytes = raw_record(slot, vacant);
    if (!bytes) return std::nullopt;
    ParsedRecord base;
    if (vacant || !parse_file_record(*bytes, base)) return index_update_from(slot, ParsedRecord{}, {});

    // A file whose attributes overflow lists its other records; read those too (one level).
    std::deque<std::vector<std::byte>> keep;  // the parsed names point into these bytes
    std::vector<ParsedRecord> extensions;
    for (const auto number : base.attribute_records) {
        if (number == slot || extensions.size() >= 64) continue;
        bool gone = false;
        auto ext = raw_record(number, gone);
        if (!ext) return std::nullopt;
        if (gone) continue;
        auto& b = keep.emplace_back(std::move(*ext));
        ParsedRecord parsed;
        if (parse_file_record(b, parsed)) extensions.push_back(std::move(parsed));
    }
    return index_update_from(slot, base, extensions);
}

}  // namespace pc::platform
