#pragma once

#ifdef _WIN32

// Reads an NTFS drive's change journal and re-reads changed files from its file table.
// Read-only: the drive is opened with GENERIC_READ; the journal is only queried and read, never
// created, resized or deleted. Needs administrator rights.

#include "core/change_journal.h"
#include "platform/unique_handle.h"

#include <string>

namespace pc::platform {

class WindowsChangeJournal final : public ChangeJournal {
public:
    explicit WindowsChangeJournal(char drive_letter);

    std::optional<JournalRange> range() override;
    // Non-blocking read; with `wait`, an empty read sleeps up to a second (cancellable) first.
    std::optional<JournalBatch> read(JournalCursor cursor, bool wait, std::stop_token stop) override;
    std::optional<IndexUpdate> record(std::uint32_t slot) override;

    const std::string& last_error() const { return error_; }

private:
    bool open();
    void fail(const char* what);
    // One raw record, fix-ups undone; empty if the slot's record isn't in use (Windows then
    // returns an earlier record, which is detected by its number).
    std::optional<std::vector<std::byte>> raw_record(std::uint64_t number, bool& vacant);

    char letter_;
    UniqueHandle volume_;
    std::uint64_t serial_ = 0;
    std::uint32_t record_bytes_ = 1024;
    std::string error_;
};

}  // namespace pc::platform

#endif
