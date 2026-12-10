#pragma once

#ifdef _WIN32

// Reads an NTFS drive's file table, read-only: the drive is opened with GENERIC_READ only and
// nothing is ever written. Needs administrator rights (Windows refuses raw drive reads otherwise).

#include "core/volume_reader.h"
#include "platform/unique_handle.h"

namespace pc::platform {

class WindowsVolume final : public VolumeReader {
public:
    explicit WindowsVolume(char drive_letter);

    std::optional<VolumeGeometry> geometry() override;
    std::optional<std::vector<DiskExtent>> mft_extents() override;
    bool read(std::uint64_t offset, std::span<std::byte> out) override;
    std::string last_error() const override { return error_; }

private:
    bool open();
    void fail(const char* what);

    char letter_;
    UniqueHandle volume_;
    std::string error_;
};

}  // namespace pc::platform

#endif
