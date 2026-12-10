#include "platform/windows_volume.h"

#include <winioctl.h>

#include <string>

namespace pc::platform {

WindowsVolume::WindowsVolume(char drive_letter) : letter_(drive_letter) {}

void WindowsVolume::fail(const char* what) {
    const DWORD code = GetLastError();
    if (code == ERROR_ACCESS_DENIED) {
        error_ = std::string(what) + ": access denied. Reading the file table needs the service to run as administrator.";
        return;
    }
    char buffer[256] = {};
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                                   buffer, sizeof buffer, nullptr);
    std::string text(buffer, n);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) text.pop_back();
    error_ = std::string(what) + ": " + (text.empty() ? "error " + std::to_string(code) : text);
}

bool WindowsVolume::open() {
    if (volume_) return true;
    // Only NTFS has an MFT to read.
    const std::wstring root = std::wstring{static_cast<wchar_t>(letter_)} + L":\\";
    wchar_t fs[MAX_PATH + 1] = {};
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, MAX_PATH + 1)) {
        fail("checking the drive");
        return false;
    }
    if (std::wstring_view(fs) != L"NTFS") {
        SetLastError(ERROR_NOT_SUPPORTED);
        error_ = "This drive does not use NTFS, so it has no file table to read.";
        return false;
    }
    // Read-only, no file cache (whole sectors straight from the drive); others keep full access.
    const std::wstring device = std::wstring(L"\\\\.\\") + static_cast<wchar_t>(letter_) + L":";
    volume_.reset(CreateFileW(device.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr));
    if (!volume_) {
        fail("opening the drive");
        return false;
    }
    return true;
}

std::optional<VolumeGeometry> WindowsVolume::geometry() {
    if (!open()) return std::nullopt;
    NTFS_VOLUME_DATA_BUFFER data{};
    DWORD returned = 0;
    if (!DeviceIoControl(volume_.get(), FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &data, sizeof data, &returned,
                         nullptr)) {
        fail("reading the drive's layout");
        return std::nullopt;
    }
    VolumeGeometry g;
    g.bytes_per_sector = data.BytesPerSector;
    g.bytes_per_cluster = data.BytesPerCluster;
    g.bytes_per_record = data.BytesPerFileRecordSegment;
    g.mft_valid_bytes = static_cast<std::uint64_t>(data.MftValidDataLength.QuadPart);
    return g;
}

std::optional<std::vector<DiskExtent>> WindowsVolume::mft_extents() {
    // Where the $MFT file's clusters are: open it for attributes only and ask for its extents.
    const std::wstring path = std::wstring{static_cast<wchar_t>(letter_)} + L":\\$MFT::$DATA";
    UniqueHandle mft(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!mft) {
        fail("opening the file table");
        return std::nullopt;
    }
    std::vector<DiskExtent> out;
    STARTING_VCN_INPUT_BUFFER in{};
    in.StartingVcn.QuadPart = 0;
    std::vector<std::byte> buffer(64 * 1024);
    while (true) {
        DWORD returned = 0;
        const BOOL ok = DeviceIoControl(mft.get(), FSCTL_GET_RETRIEVAL_POINTERS, &in, sizeof in, buffer.data(),
                                        static_cast<DWORD>(buffer.size()), &returned, nullptr);
        const DWORD code = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && code != ERROR_MORE_DATA) {
            fail("finding the file table's pieces");
            return std::nullopt;
        }
        const auto* rp = reinterpret_cast<const RETRIEVAL_POINTERS_BUFFER*>(buffer.data());
        std::int64_t vcn = rp->StartingVcn.QuadPart;
        for (DWORD i = 0; i < rp->ExtentCount; ++i) {
            const auto next = rp->Extents[i].NextVcn.QuadPart;
            const auto lcn = rp->Extents[i].Lcn.QuadPart;
            out.push_back({lcn < 0 ? DiskExtent::hole : static_cast<std::uint64_t>(lcn),
                           static_cast<std::uint64_t>(next - vcn)});
            vcn = next;
        }
        if (ok || rp->ExtentCount == 0) break;
        in.StartingVcn.QuadPart = vcn;
    }
    return out;
}

bool WindowsVolume::read(std::uint64_t offset, std::span<std::byte> out) {
    if (!open()) return false;
    OVERLAPPED at{};
    at.Offset = static_cast<DWORD>(offset);
    at.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD got = 0;
    if (!ReadFile(volume_.get(), out.data(), static_cast<DWORD>(out.size()), &got, &at)) {
        fail("reading the drive");
        return false;
    }
    if (got != out.size()) {
        error_ = "reading the drive: short read";
        return false;
    }
    return true;
}

}  // namespace pc::platform
