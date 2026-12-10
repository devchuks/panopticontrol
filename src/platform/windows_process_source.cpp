#include "platform/windows_process_source.h"

#include "core/process_monitor.h"
#include "core/store_app.h"
#include "platform/platform.h"
#include "platform/unique_handle.h"

#include <appmodel.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <mscat.h>
#include <psapi.h>
#include <softpub.h>
#include <tlhelp32.h>
#include <wintrust.h>

#include <array>
#include <string_view>

namespace pc {
namespace {

std::uint64_t ticks(const FILETIME& value) {
    return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int length = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                                          nullptr, 0, nullptr, nullptr);
    if (!bytes) {
        return {};
    }
    std::string output(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, output.data(), bytes,
                        nullptr, nullptr);
    return output;
}

LONG verify_trust(DWORD choice, WINTRUST_FILE_INFO* file, WINTRUST_CATALOG_INFO* catalog) {
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = choice;
    if (choice == WTD_CHOICE_FILE) {
        data.pFile = file;
    } else {
        data.pCatalog = catalog;
    }
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const auto result = WinVerifyTrust(nullptr, &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);
    return result;
}

struct CatalogContext {
    HCATADMIN admin = nullptr;
    HCATINFO info = nullptr;
    ~CatalogContext() {
        if (info) {
            CryptCATAdminReleaseCatalogContext(admin, info, 0);
        }
        if (admin) {
            CryptCATAdminReleaseContext(admin, 0);
        }
    }
};

SignatureStatus catalog_signature(HANDLE file, const std::wstring& path, const wchar_t* algorithm) {
    CatalogContext context;
    if (!CryptCATAdminAcquireContext2(&context.admin, nullptr, algorithm, nullptr, 0)) {
        return SignatureStatus::unavailable;
    }

    std::array<BYTE, 64> hash{};
    DWORD length = static_cast<DWORD>(hash.size());
    if (!CryptCATAdminCalcHashFromFileHandle2(context.admin, file, &length, hash.data(), 0) ||
        length > hash.size()) {
        return SignatureStatus::unavailable;
    }
    context.info = CryptCATAdminEnumCatalogFromHash(context.admin, hash.data(), length, 0, nullptr);
    if (!context.info) {
        return SignatureStatus::unsigned_file;
    }

    CATALOG_INFO catalog{};
    catalog.cbStruct = sizeof(catalog);
    if (!CryptCATCatalogInfoFromContext(context.info, &catalog, 0)) {
        return SignatureStatus::unavailable;
    }

    std::wstring tag;
    static constexpr std::wstring_view hex = L"0123456789ABCDEF";
    for (DWORD i = 0; i < length; ++i) {
        tag += hex[hash[i] >> 4];
        tag += hex[hash[i] & 0xF];
    }
    WINTRUST_CATALOG_INFO info{};
    info.cbStruct = sizeof(info);
    info.pcwszCatalogFilePath = catalog.wszCatalogFile;
    info.pcwszMemberTag = tag.c_str();
    info.pcwszMemberFilePath = path.c_str();
    info.hMemberFile = file;
    info.pbCalculatedFileHash = hash.data();
    info.cbCalculatedFileHash = length;
    info.hCatAdmin = context.admin;
    return verify_trust(WTD_CHOICE_CATALOG, nullptr, &info) == ERROR_SUCCESS
        ? SignatureStatus::signed_file : SignatureStatus::unavailable;
}

SignatureStatus file_signature(const std::wstring& path) {
    // Only open local fixed-drive executables and keep a bound on each verification.
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\' ||
        GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) {
        return SignatureStatus::unavailable;
    }
    const platform::UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart > 64 * 1024 * 1024) {
        return SignatureStatus::unavailable;
    }

    WINTRUST_FILE_INFO info{};
    info.cbStruct = sizeof(info);
    info.pcwszFilePath = path.c_str();
    info.hFile = file.get();
    const auto embedded = verify_trust(WTD_CHOICE_FILE, &info, nullptr);
    if (embedded == ERROR_SUCCESS) {
        return SignatureStatus::signed_file;
    }
    if (embedded != TRUST_E_NOSIGNATURE) {
        return SignatureStatus::unavailable;
    }
    const auto sha256 = catalog_signature(file.get(), path, BCRYPT_SHA256_ALGORITHM);
    if (sha256 == SignatureStatus::signed_file) {
        return sha256;
    }
    const auto sha1 = catalog_signature(file.get(), path, BCRYPT_SHA1_ALGORITHM);
    if (sha1 == SignatureStatus::signed_file) {
        return sha1;
    }
    return sha256 == SignatureStatus::unsigned_file && sha1 == SignatureStatus::unsigned_file
        ? SignatureStatus::unsigned_file : SignatureStatus::unavailable;
}

}  // namespace

// The full path of a process's program file, or empty.
std::wstring image_path(HANDLE process) {
    std::wstring path(1024, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            return {};
        }
        path.resize(32768);
        length = static_cast<DWORD>(path.size());
        if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) {
            return {};
        }
    }
    path.resize(length);
    return path;
}

std::optional<ProcessList> WindowsProcessSource::snapshot() {
    FILETIME snapshot_started{};
    GetSystemTimeAsFileTime(&snapshot_started);
    ProcessList list{std::chrono::steady_clock::now(), std::chrono::system_clock::now(), {},
                     platform::logical_cpu_count()};
    const platform::UniqueHandle entries(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!entries) {
        return std::nullopt;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(entries.get(), &entry); ok && list.items.size() < max_processes;
         ok = Process32NextW(entries.get(), &entry)) {
        ProcessInput item{entry.th32ProcessID, entry.th32ParentProcessID, utf8(entry.szExeFile),
                          std::nullopt, std::nullopt, std::nullopt};
        const platform::UniqueHandle process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        FILETIME start{}, exit{}, kernel{}, user{};
        if (process && GetProcessTimes(process.get(), &start, &exit, &kernel, &user)) {
            if (ticks(start) > ticks(snapshot_started)) {
                continue;  // The process ID changed after we began taking the snapshot.
            }
            item.started = ticks(start);
            item.cpu_time = ticks(kernel) + ticks(user);
            const ProcessId id{item.pid, *item.started};
            const auto known = paths_.find(id);
            item.path = known != paths_.end() ? known->second : utf8(image_path(process.get()));
            PROCESS_MEMORY_COUNTERS memory{};
            memory.cb = sizeof(memory);
            if (GetProcessMemoryInfo(process.get(), &memory, sizeof(memory))) {
                item.ram_bytes = memory.WorkingSetSize;
            }
        }
        list.items.push_back(std::move(item));
    }
    if (list.items.empty()) {
        return std::nullopt;
    }
    paths_.clear();  // keep only processes that still exist
    for (const auto& item : list.items) {
        if (item.started && !item.path.empty()) {
            paths_.emplace(ProcessId{item.pid, *item.started}, item.path);
        }
    }
    return list;
}

ProcessSignature WindowsProcessSource::signature(ProcessId id) {
    const platform::UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id.pid));
    FILETIME start{}, exit{}, kernel{}, user{};
    if (!process || !GetProcessTimes(process.get(), &start, &exit, &kernel, &user) ||
        ticks(start) != id.started) {
        return {};
    }

    const auto path = image_path(process.get());
    if (path.empty()) {
        return {};
    }
    auto status = file_signature(path);
    const auto text = utf8(path);
    if (status == SignatureStatus::unsigned_file && in_store_app_folder(text)) {
        // Only Windows can give a process package identity, so this can't be faked by copying a
        // program into a folder that happens to be called WindowsApps.
        UINT32 chars = 0;
        if (GetPackageFullName(process.get(), &chars, nullptr) == ERROR_INSUFFICIENT_BUFFER) {
            status = SignatureStatus::store_app;
        }
    }
    return {status, text};
}

}  // namespace pc
