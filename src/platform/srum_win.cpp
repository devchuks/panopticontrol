#include "platform/windows_network.h"

#include "core/budget.h"
#include "core/network.h"
#include "core/srum_energy.h"
#include "platform/pipe_security_win.h"
#include "platform/unique_handle.h"

#include <windows.h>
#include <esent.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <map>
#include <set>

namespace pc::platform {
namespace {

using nlohmann::json;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
constexpr std::uint64_t mib = 1024 * 1024;
constexpr auto copy_limit = 128 * mib;  // Database and all copied recovery logs combined.
constexpr auto energy_export_limit = 64 * mib;
constexpr auto scratch_margin = 16 * mib;  // ESE replay, temp files and concurrent small writes.
constexpr auto scratch_reserve = (std::max)(copy_limit, energy_export_limit) + scratch_margin;
static_assert(scratch_reserve < Limits{}.max_data_dir_bytes);
constexpr auto folder_headroom = Limits{}.max_data_dir_bytes - scratch_reserve;
constexpr JET_API_PTR cache_pages = 512;  // Process-wide ESE page cache ceiling, in database pages.
constexpr auto network_table = L"{973F5D5C-1D90-4944-BE8E-24B94231A174}";
constexpr auto energy_export_timeout = 90s;

struct Scratch {
    fs::path folder;
    bool created;
    ~Scratch() {
        if (created) {
            std::error_code error;
            fs::remove_all(folder, error);
        }
    }
};

struct Ese {
    JET_INSTANCE instance = JET_instanceNil;
    JET_SESID session = JET_sesidNil;
    JET_DBID database = JET_dbidNil;

    ~Ese() {
        if (database != JET_dbidNil) JetCloseDatabase(session, database, 0);
        if (session != JET_sesidNil) JetEndSession(session, 0);
        if (instance != JET_instanceNil) JetTerm(instance);
    }
};

struct Table {
    JET_SESID session;
    JET_TABLEID id = JET_tableidNil;

    Table(Ese& ese, const wchar_t* name) : session(ese.session) {
        JetOpenTableW(session, ese.database, name, nullptr, 0, JET_bitTableReadOnly, &id);
    }
    ~Table() { if (id != JET_tableidNil) JetCloseTable(session, id); }
    explicit operator bool() const { return id != JET_tableidNil; }

    JET_COLUMNID column(const wchar_t* name) const {
        JET_COLUMNDEF definition{};
        definition.cbStruct = sizeof(definition);
        if (!*this || JetGetTableColumnInfoW(session, id, name, &definition,
                                             sizeof(definition), JET_ColInfo) < JET_errSuccess) return 0;
        return definition.columnid;
    }
    template <typename T>
    std::optional<T> field(JET_COLUMNID column) const {
        T value{};
        unsigned long bytes = 0;
        if (!column || JetRetrieveColumn(session, id, column, &value, sizeof(value), &bytes, 0, nullptr)
                != JET_errSuccess || bytes != sizeof(value)) return {};
        return value;
    }
};

DWORD copy_shared(const fs::path& source, const fs::path& destination,
                  std::uint64_t& remaining, std::stop_token stop) {
    UniqueHandle input(CreateFileW(source.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!input) return GetLastError();
    BY_HANDLE_FILE_INFORMATION metadata{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(input.get(), &metadata) ||
        !GetFileSizeEx(input.get(), &size) ||
        (metadata.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        return ERROR_INVALID_DATA;
    }
    if (size.QuadPart < 0 || static_cast<std::uint64_t>(size.QuadPart) > remaining) return ERROR_FILE_TOO_LARGE;
    UniqueHandle output(CreateFileW(destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr));
    if (!output) return GetLastError();
    std::array<std::byte, 64 * 1024> chunk{};
    auto left = static_cast<std::uint64_t>(size.QuadPart);
    while (left > 0 && !stop.stop_requested()) {
        const auto want = static_cast<DWORD>((std::min)(left, static_cast<std::uint64_t>(chunk.size())));
        DWORD read = 0, written = 0;
        if (!ReadFile(input.get(), chunk.data(), want, &read, nullptr) || read == 0 ||
            !WriteFile(output.get(), chunk.data(), read, &written, nullptr) || read != written)
            return ERROR_READ_FAULT;
        left -= read;
        remaining -= read;
    }
    return stop.stop_requested() ? ERROR_CANCELLED : ERROR_SUCCESS;
}

DWORD copy_snapshot(const fs::path& source, const fs::path& scratch, bool& recovery,
                    std::stop_token stop) {
    std::uint64_t remaining = copy_limit;
    constexpr auto database = L"SRUDB.dat";
    const auto copied = copy_shared(source / database, scratch / database, remaining, stop);
    if (copied != ERROR_SUCCESS) return copied;
    JET_DBINFOMISC info{};
    if (JetGetDatabaseFileInfoW((scratch / database).c_str(), &info, sizeof(info), JET_DbInfoMisc) < 0)
        return ERROR_INVALID_DATA;
    recovery = info.dbstate != JET_dbstateCleanShutdown;
    if (!recovery) return ERROR_SUCCESS;
    std::error_code ec;
    fs::directory_iterator entry(source, ec), end;
    for (; !ec && entry != end; entry.increment(ec)) {
        auto file = entry->path().filename().wstring();
        std::transform(file.begin(), file.end(), file.begin(), [](wchar_t c) {
            return static_cast<wchar_t>(std::towlower(c));
        });
        if (file.starts_with(L"sru") && (file.ends_with(L".log") || file.ends_with(L".jtx"))) {
            const auto status = copy_shared(entry->path(), scratch / entry->path().filename(), remaining, stop);
            if (status != ERROR_SUCCESS) return status;
        }
    }
    return ec ? ERROR_READ_FAULT : ERROR_SUCCESS;
}

bool open_snapshot(Ese& ese, const fs::path& original, const fs::path& scratch, bool recover) {
    const auto copy = scratch / original.filename();
    const auto folder = scratch.wstring() + L"\\";
    if (JetSetSystemParameterW(nullptr, JET_sesidNil, JET_paramCacheSizeMax, cache_pages, nullptr)
            < JET_errSuccess ||
        JetCreateInstanceW(&ese.instance, L"Panopticontrol SRUM") < JET_errSuccess) return false;
    auto parameter = [&](unsigned long key, JET_API_PTR value, const wchar_t* path) {
        return JetSetSystemParameterW(&ese.instance, JET_sesidNil, key, value, path) >= JET_errSuccess;
    };
    if (!parameter(JET_paramSystemPath, 0, folder.c_str()) ||
        !parameter(JET_paramTempPath, 0, (scratch / L"temp.edb").c_str()) ||
        !parameter(JET_paramLogFilePath, 0, folder.c_str()) ||
        !parameter(JET_paramBaseName, 0, L"sru") ||
        !parameter(JET_paramAlternateDatabaseRecoveryPath, 0, folder.c_str()) ||
        !parameter(JET_paramRecovery, 0, recover ? L"On" : L"Off")) return false;
    auto old_path = original.wstring();
    auto new_path = copy.wstring();
    JET_RSTMAP_W map{old_path.data(), new_path.data()};
    JET_RSTINFO_W restore{};
    restore.cbStruct = sizeof(restore);
    restore.rgrstmap = &map;
    restore.crstmap = 1;
    const auto started = recover ? JetInit3W(&ese.instance, &restore, JET_bitReplayIgnoreMissingDB)
                                 : JetInit(&ese.instance);
    return started >= JET_errSuccess && JetBeginSessionW(ese.instance, &ese.session, nullptr, nullptr) >= 0 &&
           JetAttachDatabaseW(ese.session, copy.c_str(), JET_bitDbReadOnly) >= 0 &&
           JetOpenDatabaseW(ese.session, copy.c_str(), nullptr, &ese.database, JET_bitDbReadOnly) >= 0;
}

std::string app_name(std::wstring_view label) {
    const auto slash = label.find_last_of(L"\\/");
    if (slash != std::wstring_view::npos) label.remove_prefix(slash + 1);
    if (label.size() > 128) label = label.substr(0, 128);
    const auto size = static_cast<int>(label.size());
    if (size == 0) return {};
    const auto bytes = WideCharToMultiByte(CP_UTF8, 0, label.data(), size, nullptr, 0, nullptr, nullptr);
    if (bytes == 0) return {};
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, label.data(), size, result.data(), bytes, nullptr, nullptr);
    return result;
}

struct IdentityMap {
    std::set<std::int32_t> this_user;
    std::map<std::int32_t, std::string> apps;
    bool usable = false;
};

IdentityMap identities(Ese& ese, PSID user, std::stop_token stop) {
    const Table table(ese, L"SruDbIdMapTable");
    const auto id = table.column(L"IdIndex");
    const auto kind = table.column(L"IdType");
    const auto blob = table.column(L"IdBlob");
    if (!id || !kind || !blob) return {};
    IdentityMap result;
    auto step = JetMove(table.session, table.id, JET_MoveFirst, 0);
    unsigned rows = 0;
    for (; step == JET_errSuccess && rows < 8192 && !stop.stop_requested();
         step = JetMove(table.session, table.id, JET_MoveNext, 0), ++rows) {
        const auto index = table.field<std::int32_t>(id);
        const auto type = table.field<std::uint8_t>(kind);
        if (!index || !type) continue;
        std::array<wchar_t, 1024> value{};
        unsigned long bytes = 0;
        if (JetRetrieveColumn(table.session, table.id, blob, value.data(), sizeof(value), &bytes, 0, nullptr)
                != JET_errSuccess || bytes == 0 || bytes > sizeof(value)) continue;
        if (*type == 3) {
            const auto* sid = reinterpret_cast<const unsigned char*>(value.data());
            if (bytes >= 8 && bytes == 8u + 4u * sid[1] && IsValidSid(value.data()) &&
                EqualSid(value.data(), user)) result.this_user.insert(*index);
        } else if (bytes % sizeof(wchar_t) == 0) {
            const std::wstring_view label(value.data(), bytes / sizeof(wchar_t));
            auto name = app_name(label.substr(0, label.find(L'\0')));
            if (!name.empty()) result.apps.emplace(*index, std::move(name));
        }
    }
    result.usable = step == JET_errNoCurrentRecord;
    return result;
}

struct Count {
    std::uint64_t sent = 0;
    std::uint64_t received = 0;
};

json read_network(Ese& ese, const IdentityMap& ids, std::stop_token stop) {
    const Table table(ese, network_table);
    const auto sent = table.column(L"BytesSent"), received = table.column(L"BytesRecvd");
    const auto app = table.column(L"AppId"), user = table.column(L"UserId"), at = table.column(L"TimeStamp");
    if (!sent || !received || !app || !user || !at) return {{"state", "schema_unavailable"}};
    if (ids.this_user.empty()) return {{"state", "no_user_data"}};
    std::map<std::pair<int, std::int32_t>, Count> totals;
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto month = local_network_day(now).month;
    const auto week = local_network_day(now - 6 * 86400).key;
    auto step = JetMove(table.session, table.id, JET_MoveLast, 0);
    unsigned rows = 0;
    for (; step == JET_errSuccess && rows < 50'000 && !stop.stop_requested();
         step = JetMove(table.session, table.id, JET_MovePrevious, 0), ++rows) {
        const auto owner = table.field<std::int32_t>(user);
        if (!owner || !ids.this_user.contains(*owner)) continue;
        const auto application = table.field<std::int32_t>(app);
        const auto stamp = table.field<double>(at);
        const auto tx = table.field<std::int64_t>(sent);
        const auto rx = table.field<std::int64_t>(received);
        if (!application || !stamp || !tx || !rx || *tx < 0 || *rx < 0 ||
            *tx > 1'000'000'000'000'000ll || *rx > 1'000'000'000'000'000ll ||
            !std::isfinite(*stamp) || *stamp < 25000 || *stamp > 80000) continue;
        const auto epoch = static_cast<std::int64_t>((*stamp - 25569.0) * 86400.0 + 0.5);
        const auto day = local_network_day(epoch);
        if (epoch > now || day.key < (std::min)(month * 100 + 1, week)) continue;
        auto& total = totals[{day.key, *application}];
        total.sent += static_cast<std::uint64_t>(*tx);
        total.received += static_cast<std::uint64_t>(*rx);
    }
    if (stop.stop_requested()) return {{"state", "cancelled"}};
    if (step < JET_errSuccess && step != JET_errNoCurrentRecord) return {{"state", "read_failed"}};
    json result = json::array();
    for (auto row = totals.rbegin(); row != totals.rend() && result.size() < 512; ++row) {
        const auto [day, index] = row->first;
        const auto name = ids.apps.find(index);
        result.push_back({{"day", day}, {"app_id", index}, {"name", name == ids.apps.end() ? "" : name->second},
                          {"bytes_sent", row->second.sent}, {"bytes_received", row->second.received}});
    }
    return {{"state", totals.empty() ? "no_user_data" : "ok"}, {"rows", std::move(result)},
            {"partial", rows == 50'000 || totals.size() > 512}};
}

bool elevated() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    const UniqueHandle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    return GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size) &&
           elevation.TokenIsElevated != 0;
}

// Per-app battery use. Windows decodes its energy estimation records only through the documented
// `powercfg /srumutil` export, which needs an elevated caller (a normal user gets status 5). The
// export goes into the service's own temp folder, runs in a job that dies with the service, and
// is deleted with the scratch folder.
json read_battery(const fs::path& scratch, const std::wstring& user_sid, std::stop_token stop) {
    if (!elevated()) return {{"state", "needs_admin"}};
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, static_cast<UINT>(std::size(system)));
    if (!length || length >= std::size(system)) return {{"state", "unavailable"}};
    const auto output = scratch / L"energy.csv";
    std::wstring command = L"\"" + (fs::path(system) / L"powercfg.exe").wstring() +
                           L"\" /srumutil /output \"" + output.wstring() + L"\" /csv";

    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = 256 * 1024 * 1024;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return {{"state", "unavailable"}};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, scratch.c_str(), &startup, &process))
        return {{"state", "unavailable"}, {"win32_error", GetLastError()}};
    const UniqueHandle child(process.hProcess), thread(process.hThread);
    if (!AssignProcessToJobObject(job.get(), child.get())) {
        TerminateProcess(child.get(), 1);
        return {{"state", "unavailable"}};
    }
    ResumeThread(thread.get());
    const auto deadline = std::chrono::steady_clock::now() + energy_export_timeout;
    DWORD waited = WAIT_TIMEOUT;
    std::error_code ec;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline &&
           (waited = WaitForSingleObject(child.get(), 250)) == WAIT_TIMEOUT) {
        const auto bytes = fs::file_size(output, ec);
        if (!ec && bytes > energy_export_limit) {
            TerminateJobObject(job.get(), 1);
            WaitForSingleObject(child.get(), 1000);
            return {{"state", "data_budget"}};
        }
    }
    if (waited != WAIT_OBJECT_0) {
        TerminateJobObject(job.get(), 1);
        return {{"state", stop.stop_requested() ? "cancelled" : "timed_out"}};
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(child.get(), &exit_code);
    if (exit_code == ERROR_ACCESS_DENIED) return {{"state", "needs_admin"}};
    const auto size = fs::file_size(output, ec);
    if (exit_code != 0 || ec) return {{"state", "export_failed"}, {"exit_code", exit_code}};
    if (size > energy_export_limit) return {{"state", "data_budget"}};
    std::ifstream csv(output, std::ios::binary);
    if (!csv) return {{"state", "export_failed"}};
    SrumEnergyOptions options;
    for (const auto c : user_sid) options.user_sid += static_cast<char>(c);  // SID strings are ASCII
    options.now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return summarize_srum_energy(csv, options);
}

fs::path system_srum_folder() {
    wchar_t path[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(path, static_cast<UINT>(std::size(path)));
    return length && length < std::size(path) ? fs::path(path) / L"sru" : fs::path{};
}

json read_network_history(const fs::path& system, const fs::path& scratch, PSID user,
                          std::stop_token stop) {
    if (system.empty()) return {{"state", "unavailable"}};
    const auto folder = scratch / L"network";
    std::error_code ec;
    // The ESE instance below is destroyed before this guard removes the snapshot.
    const Scratch snapshot{folder, fs::create_directory(folder, ec)};
    if (!snapshot.created) return {{"state", "scratch_unavailable"}};
    bool recover = false;
    const auto copied = copy_snapshot(system, folder, recover, stop);
    if (copied != ERROR_SUCCESS)
        return {{"state", copied == ERROR_ACCESS_DENIED ? "access_denied" :
                          copied == ERROR_SHARING_VIOLATION ? "source_locked" :
                          copied == ERROR_FILE_TOO_LARGE ? "data_budget" :
                          copied == ERROR_CANCELLED ? "cancelled" : "snapshot_failed"}, {"win32_error", copied}};
    if (stop.stop_requested()) return {{"state", "cancelled"}};
    Ese ese;
    if (!open_snapshot(ese, system / L"SRUDB.dat", folder, recover)) return {{"state", "snapshot_unusable"}};
    const auto ids = identities(ese, user, stop);
    if (stop.stop_requested()) return {{"state", "cancelled"}};
    if (!ids.usable) return {{"state", "identity_unavailable"}};
    return read_network(ese, ids, stop);
}

json read_srum(const DataDir& data, const fs::path& source, bool include_battery, std::stop_token stop) {
    if (folder_size(data.root()) > folder_headroom) return {{"state", "data_budget"}};
    PSID raw_sid = nullptr;
    const auto sid = current_user_sid();
    if (sid.empty() || !ConvertStringSidToSidW(sid.c_str(), &raw_sid)) return {{"state", "identity_unavailable"}};
    const std::unique_ptr<void, decltype(&LocalFree)> owner(raw_sid, LocalFree);
    const auto folder = data.make_temp_file_path("srum");
    std::error_code ec;
    const Scratch scratch{folder, fs::create_directory(folder, ec)};
    if (!scratch.created) return {{"state", "scratch_unavailable"}};
    auto network = read_network_history(source, scratch.folder, owner.get(), stop);
    if (!include_battery) return network;
    json battery;
    if (stop.stop_requested()) {
        battery = {{"state", "cancelled"}};
    } else if (fs::exists(scratch.folder / L"network", ec) || ec) {
        // If disposal failed, the outer guard retries it. Do not let exports overlap.
        battery = {{"state", "scratch_unavailable"}};
    } else if (folder_size(data.root()) > Limits{}.max_data_dir_bytes - energy_export_limit - scratch_margin) {
        battery = {{"state", "data_budget"}};
    } else {
        battery = read_battery(scratch.folder, sid, stop);
    }
    const auto ok = [](const json& part) { return part.value("state", std::string{}) == "ok"; };
    const auto state = stop.stop_requested() ? "cancelled"
                     : ok(network) || ok(battery) ? "ok"
                     : network.value("state", std::string{"unavailable"});
    return {{"state", state}, {"network", std::move(network)}, {"battery", std::move(battery)}};
}

}  // namespace

json read_srum_network(const DataDir& data, const fs::path& source, std::stop_token stop) {
    return read_srum(data, source, false, stop);
}

json network_srum(const DataDir& data, std::stop_token stop) {
    return read_srum(data, system_srum_folder(), true, stop);
}

}  // namespace pc::platform
