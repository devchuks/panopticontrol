#include "platform/windows_live_trace.h"

#include "platform/tray_win.h"
#include "platform/unique_handle.h"

#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

namespace pc::platform {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr wchar_t trace_name[] = L"Panopticontrol-Live";
constexpr auto owner_mutex_name = L"Global\\Panopticontrol.LiveTrace.Owner";
constexpr GUID session_guid{0xe0e81f92, 0x8911, 0x4bc5, {0xb9, 0xbf, 0x35, 0xed, 0xf4, 0xe0, 0x8e, 0x27}};
constexpr GUID thread_guid{0x3d6fa8d1, 0xfe05, 0x11d0, {0x9d, 0xda, 0, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
constexpr GUID disk_guid{0x3d6fa8d4, 0xfe05, 0x11d0, {0x9d, 0xda, 0, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
constexpr GUID tcp_guid{0x9a280ac0, 0xc8e0, 0x11d1, {0x84, 0xe2, 0, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}};
constexpr GUID udp_guid{0xbf3a50c5, 0xa9c9, 0x4988, {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}};
constexpr GUID file_guid{0x90cbdc39, 0x4a3e, 0x11d1, {0x84, 0xf4, 0, 0, 0xf8, 0x04, 0x64, 0xe3}};

constexpr ULONG base_flags = EVENT_TRACE_FLAG_THREAD | EVENT_TRACE_FLAG_DISK_IO |
                             EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_NO_SYSCONFIG;
constexpr ULONG watch_flags = EVENT_TRACE_FLAG_DISK_FILE_IO | EVENT_TRACE_FLAG_FILE_IO |
                              EVENT_TRACE_FLAG_FILE_IO_INIT;
const TRACEHANDLE invalid_reader = INVALID_PROCESSTRACE_HANDLE;
constexpr std::uint64_t ticks_per_second = 10'000'000;
constexpr std::size_t max_threads = 16'384;
constexpr auto watch_duration = 60s;

struct TraceProperties {
    EVENT_TRACE_PROPERTIES properties{};
    wchar_t name[64]{};
    wchar_t logfile[1024]{};

    explicit TraceProperties(bool query = false) {
        properties.Wnode.BufferSize = sizeof(*this);
        properties.Wnode.Guid = session_guid;
        properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        properties.LoggerNameOffset = offsetof(TraceProperties, name);
        if (query) properties.LogFileNameOffset = offsetof(TraceProperties, logfile);
    }
};

template<typename T>
std::optional<T> field(const EVENT_RECORD& record, std::size_t offset) {
    if (!record.UserData || offset + sizeof(T) > record.UserDataLength) return {};
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(record.UserData) + offset, sizeof(value));
    return value;
}

std::uint64_t filetime_now() {
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    return (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

UniqueHandle claim_owner() {
    UniqueHandle owner(CreateMutexW(nullptr, FALSE, owner_mutex_name));
    if (!owner || GetLastError() == ERROR_ALREADY_EXISTS) return {};
    return owner;
}

bool recover_orphan() {
    TraceProperties trace(true);
    const auto result = ControlTraceW(0, trace_name, &trace.properties, EVENT_TRACE_CONTROL_QUERY);
    if (result == ERROR_WMI_INSTANCE_NOT_FOUND) return true;
    if (result != ERROR_SUCCESS || trace.properties.Wnode.Guid != session_guid ||
        (trace.properties.LogFileMode & EVENT_TRACE_SYSTEM_LOGGER_MODE) == 0) return false;
    TraceProperties stop(true);
    return ControlTraceW(0, trace_name, &stop.properties, EVENT_TRACE_CONTROL_STOP) == ERROR_SUCCESS;
}

struct WatchPath {
    std::wstring device;
    std::wstring dos;

    bool matches(std::wstring_view path) const {
        if (path == device) return true;
        if (path.starts_with(L"\\??\\")) path.remove_prefix(4);
        return path.size() == dos.size() && path.size() >= 2 &&
               CompareStringOrdinal(path.data(), 2, dos.data(), 2, TRUE) == CSTR_EQUAL &&
               path.substr(2) == std::wstring_view(dos).substr(2);
    }
};

WatchPath watch_path(std::string_view path) {
    if (path.size() < 4 || path.size() > 2048 || path[1] != ':' || (path[2] != '\\' && path[2] != '/') ||
        path.find(':', 2) != path.npos || path.find('\0') != path.npos ||
        !((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))) return {};
    const auto size = static_cast<int>(path.size());
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), size, nullptr, 0);
    if (length == 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), size, wide.data(), length)) return {};
    const wchar_t drive[] = {wide.front(), L':', L'\0'};
    const auto tail = std::filesystem::path(wide).lexically_normal().relative_path().wstring();
    if (tail.empty() || tail.back() == L'\\' || tail.back() == L'/' ||
        tail.find_first_of(L"*?\"<>|") != std::wstring::npos) return {};
    wchar_t mapping[1024]{};
    if (!QueryDosDeviceW(drive, mapping, static_cast<DWORD>(std::size(mapping))) ||
        !std::wstring_view(mapping).starts_with(L"\\Device\\HarddiskVolume")) return {};
    auto normalized_tail = tail;
    std::replace(normalized_tail.begin(), normalized_tail.end(), L'/', L'\\');
    return {std::wstring(mapping) + L"\\" + normalized_tail, std::wstring(drive) + L"\\" + normalized_tail};
}

PROPERTY_DATA_DESCRIPTOR property(const wchar_t* name) {
    PROPERTY_DATA_DESCRIPTOR descriptor{};
    descriptor.PropertyName = reinterpret_cast<ULONGLONG>(name);
    descriptor.ArrayIndex = ULONG_MAX;
    return descriptor;
}

std::optional<std::uint64_t> file_number(EVENT_RECORD& record, const wchar_t* name) {
    auto descriptor = property(name);
    ULONG size = 0;
    std::uint64_t value = 0;
    if (TdhGetPropertySize(&record, 0, nullptr, 1, &descriptor, &size) != ERROR_SUCCESS ||
        (size != sizeof(std::uint32_t) && size != sizeof(value)) ||
        TdhGetProperty(&record, 0, nullptr, 1, &descriptor, size, reinterpret_cast<PBYTE>(&value)) != ERROR_SUCCESS)
        return {};
    return value;
}

std::wstring file_name(EVENT_RECORD& record, const wchar_t* name) {
    auto descriptor = property(name);
    ULONG size = 0;
    if (TdhGetPropertySize(&record, 0, nullptr, 1, &descriptor, &size) != ERROR_SUCCESS ||
        size < sizeof(wchar_t) || size > 8192 || size % sizeof(wchar_t) != 0) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (TdhGetProperty(&record, 0, nullptr, 1, &descriptor, size, reinterpret_cast<PBYTE>(value.data())) != ERROR_SUCCESS)
        return {};
    if (const auto end = value.find(L'\0'); end != value.npos) value.resize(end);
    return value;
}

}  // namespace

std::optional<LiveTraceEvent> decode_live_event(const EVENT_RECORD& record, std::uint64_t frequency) {
    const auto& header = record.EventHeader;
    const auto& provider = header.ProviderId;
    const auto opcode = header.EventDescriptor.Opcode;
    const auto version = header.EventDescriptor.Version;
    if (header.TimeStamp.QuadPart <= 0) return {};
    auto at = static_cast<std::uint64_t>(header.TimeStamp.QuadPart);

    if (provider == tcp_guid || provider == udp_guid) {
        const bool sent = opcode == 10 || opcode == 26;
        if (!sent && opcode != 11 && opcode != 27) return {};
        if (version != 2 && version != 3) return {};
        const auto pid = field<std::uint32_t>(record, 0);
        const auto bytes = field<std::uint32_t>(record, 4);
        if (!pid || !bytes || !*pid || *pid == ULONG_MAX) return {};
        return LiveTraceEvent{sent ? TraceEventKind::sent : TraceEventKind::received, at, *pid, 0, *bytes};
    }
    if (provider == thread_guid && (opcode == 1 || opcode == 2 || opcode == 3) && version >= 2) {
        const auto pid = field<std::uint32_t>(record, 0);
        const auto tid = field<std::uint32_t>(record, 4);
        if (!pid || !tid || !*tid) return {};
        return LiveTraceEvent{opcode == 2 ? TraceEventKind::thread_end : TraceEventKind::thread_start, at, *tid, *pid};
    }
    if (provider != disk_guid || (opcode != 10 && opcode != 11) || version != 3 || frequency == 0) return {};

    const std::size_t pointer_size = header.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER ? 4 : 8;
    const auto bytes = field<std::uint32_t>(record, 8);
    const auto elapsed = field<std::uint64_t>(record, 24 + 2 * pointer_size);
    const auto tid = field<std::uint32_t>(record, 32 + 2 * pointer_size);
    if (!bytes || !elapsed || !tid || !*tid || *tid == ULONG_MAX) return {};
    // The disk record is timestamped on completion. Use the issuing time for lifetime checks.
    const auto ticks = static_cast<long double>(*elapsed) * ticks_per_second / frequency;
    if (ticks >= static_cast<long double>(at)) return {};
    at -= static_cast<std::uint64_t>(ticks);
    return LiveTraceEvent{opcode == 10 ? TraceEventKind::disk_read : TraceEventKind::disk_written, at, *tid, 0, *bytes};
}

unsigned long update_live_file_events(bool enabled, const LiveTraceControl& control) {
    TraceProperties trace(true);
    auto& properties = trace.properties;
    const auto queried = control(properties, EVENT_TRACE_CONTROL_QUERY);
    if (queried != ERROR_SUCCESS) return queried;
    if ((properties.LogFileMode & EVENT_TRACE_REAL_TIME_MODE) == 0) return ERROR_INVALID_DATA;
    // Keep the running session's real-time mode. A zero mode would request turning delivery off.
    properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    properties.LogFileNameOffset = 0;
    if (enabled) properties.EnableFlags |= watch_flags;
    else properties.EnableFlags &= ~watch_flags;
    return control(properties, EVENT_TRACE_CONTROL_UPDATE);
}

struct WindowsLiveTrace::Impl {
    struct ThreadOwner { std::uint32_t pid; std::uint64_t since; };

    std::mutex control_mutex;
    std::mutex event_mutex;
    std::condition_variable reader_ready;
    TRACEHANDLE reader = invalid_reader;
    bool reading = false;
    bool exiting = false;
    TRACEHANDLE session = 0;
    UniqueHandle ownership;
    bool wanted = false;
    std::string_view state = "inactive";
    std::string_view watch_state = "inactive";
    Clock::time_point last_sample;
    Clock::time_point watch_until;
    std::uint64_t watch_since = 0;
    ULONG events_lost = 0;
    ULONG buffers_lost = 0;
    WatchPath target;
    std::uint64_t frequency = 0;
    std::atomic<bool> callback_error{false};
    std::map<std::uint32_t, ThreadOwner> threads;
    LiveActivity activity;
    std::thread consumer;

    Impl() {
        LARGE_INTEGER rate{};
        if (QueryPerformanceFrequency(&rate) && rate.QuadPart > 0)
            frequency = static_cast<std::uint64_t>(rate.QuadPart);
        if (process_is_elevated()) {
            const auto lock = claim_owner();
            if (lock) recover_orphan();
        }
        consumer = std::thread([this] {
            std::unique_lock lock(event_mutex);
            while (true) {
                reader_ready.wait(lock, [&] { return reading || exiting; });
                if (exiting) return;
                auto handle = reader;
                lock.unlock();
                ProcessTrace(&handle, 1, nullptr, nullptr);
                lock.lock();
                reading = false;
                reader_ready.notify_all();
            }
        });
    }

    ~Impl() {
        stop();
        {
            std::lock_guard lock(event_mutex);
            exiting = true;
        }
        reader_ready.notify_all();
        consumer.join();
    }

    void start() {
        state = "needs_admin";
        if (!process_is_elevated()) return;
        ownership = claim_owner();
        state = "session_conflict";
        if (!ownership || !recover_orphan()) {
            ownership.reset();
            return;
        }
        TraceProperties config;
        auto& p = config.properties;
        p.Wnode.ClientContext = 1;  // ETW uses QPC, ProcessTrace converts to FILETIME.
        p.BufferSize = 64;
        p.MinimumBuffers = 4;
        p.MaximumBuffers = 64;
        p.FlushTimer = 1;
        p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE;
        p.EnableFlags = base_flags;
        const auto status = StartTraceW(&session, trace_name, &p);
        if (status != ERROR_SUCCESS) {
            session = 0;
            ownership.reset();
            state = status == ERROR_ACCESS_DENIED ? "needs_admin" :
                    status == ERROR_ALREADY_EXISTS ? "session_conflict" : "unavailable";
            return;
        }

        EVENT_TRACE_LOGFILEW trace{};
        std::copy_n(trace_name, std::size(trace_name), config.name);
        trace.LoggerName = config.name;
        trace.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
        trace.Context = this;
        trace.EventRecordCallback = [](PEVENT_RECORD record) {
            auto* self = static_cast<Impl*>(record->UserContext);
            try { self->ingest(*record); }
            catch (...) { self->callback_error.store(true, std::memory_order_relaxed); }
        };
        reader = OpenTraceW(&trace);
        if (reader == invalid_reader) {
            stop();
            state = "unavailable";
            return;
        }
        events_lost = buffers_lost = 0;
        callback_error = false;
        last_sample = Clock::time_point{};
        state = "warming_up";
        {
            std::lock_guard lock(event_mutex);
            reading = true;
        }
        reader_ready.notify_one();
    }

    void stop() {
        if (session) {
            TraceProperties p(true);
            ControlTraceW(session, nullptr, &p.properties, EVENT_TRACE_CONTROL_STOP);
            session = 0;
        }
        if (reader != invalid_reader) {
            CloseTrace(reader);
            std::unique_lock lock(event_mutex);
            reader_ready.wait(lock, [&] { return !reading; });
            reader = invalid_reader;
        }
        ownership.reset();
        {
            std::lock_guard lock(event_mutex);
            target = {};
            threads.clear();
            activity = {};
        }
        watch_state = "inactive";
        state = "inactive";
    }

    ULONG set_watch_flags(bool enable) {
        return update_live_file_events(enable, [this](auto& props, auto command) {
            return ControlTraceW(session, nullptr, &props, command);
        });
    }

    void end_watch(std::string_view result) {
        if (watch_state != "watching") return;
        {
            std::lock_guard lock(event_mutex);
            target = {};
            activity.end_watch();
        }
        if (set_watch_flags(false) != ERROR_SUCCESS) {
            stop();  // Stop delivery if we cannot remove the file provider flags.
            if (wanted) start();
        }
        watch_state = result;
    }

    void file_event(EVENT_RECORD& record, std::uint64_t at) {
        if (target.device.empty() || at < watch_since || Clock::now() >= watch_until) return;
        const auto opcode = record.EventHeader.EventDescriptor.Opcode;
        if (opcode == 0 || opcode == 32 || opcode == 36 || opcode == 64) {
            const auto key = file_number(record, L"FileObject");
            const auto path = file_name(record, opcode == 64 ? L"OpenPath" : L"FileName");
            if (key && !path.empty()) activity.file_name(*key, target.matches(path));
        } else if (opcode == 35 || opcode == 66 || opcode == 70 || opcode == 71) {
            if (const auto key = file_number(record, L"FileObject")) activity.file_name(*key, false);
            if (const auto key = file_number(record, L"FileKey")) activity.file_name(*key, false);
        } else if (opcode == 68) {
            const auto key = file_number(record, L"FileKey");
            const auto object = file_number(record, L"FileObject");
            const auto watched = key && activity.watches_file(*key) ? key : object;
            if (!watched || !activity.watches_file(*watched)) return;
            const auto tid = file_number(record, L"TTID");
            const auto request = file_number(record, L"IrpPtr");
            if (!tid || !request || *tid > ULONG_MAX) return;
            const auto owner = threads.find(static_cast<std::uint32_t>(*tid));
            if (owner != threads.end() && owner->second.since <= at)
                activity.file_write(*watched, *request, owner->second.pid, at);
        } else if (opcode == 76) {
            const auto request = file_number(record, L"IrpPtr");
            const auto status = file_number(record, L"NtStatus");
            if (request && status) activity.file_complete(*request, at, *status == ERROR_SUCCESS);
        }
    }

    void ingest(EVENT_RECORD& record) {
        const auto event = decode_live_event(record, frequency);
        if (!event && record.EventHeader.ProviderId != file_guid) return;
        std::lock_guard lock(event_mutex);
        if (!event) {
            if (record.EventHeader.TimeStamp.QuadPart > 0)
                file_event(record, static_cast<std::uint64_t>(record.EventHeader.TimeStamp.QuadPart));
            return;
        }
        const auto& e = *event;
        switch (e.kind) {
        case TraceEventKind::thread_start: {
            auto current = threads.find(e.subject);
            if (current != threads.end() && current->second.since > e.at) break;
            if (current == threads.end() && threads.size() == max_threads) {
                activity.unattributed();
                break;
            }
            threads.insert_or_assign(e.subject, ThreadOwner{e.pid, e.at});
            break;
        }
        case TraceEventKind::thread_end: {
            auto current = threads.find(e.subject);
            if (current != threads.end() && current->second.since <= e.at && current->second.pid == e.pid)
                threads.erase(current);
            break;
        }
        case TraceEventKind::sent: activity.add(e.subject, e.at, ActivityKind::sent, e.bytes); break;
        case TraceEventKind::received: activity.add(e.subject, e.at, ActivityKind::received, e.bytes); break;
        case TraceEventKind::disk_read:
        case TraceEventKind::disk_written: {
            const auto owner = threads.find(e.subject);
            if (owner == threads.end() || owner->second.since > e.at) {
                activity.unattributed();
                break;
            }
            const auto kind = e.kind == TraceEventKind::disk_read ? ActivityKind::read : ActivityKind::written;
            activity.add(owner->second.pid, e.at, kind, e.bytes);
            break;
        }
        }
    }

    LiveTraceSample sample(std::span<const ProcessRow> processes, const ProcessGpuUse* gpu) {
        const auto now = Clock::now();
        if (watch_state == "watching" && now >= watch_until) end_watch("expired");
        bool alive;
        {
            std::lock_guard lock(event_mutex);
            alive = reading;
        }
        if (session && !alive) {
            stop();
            state = "unavailable";
        }
        TraceProperties stats(true);
        const bool queried = session &&
            ControlTraceW(session, nullptr, &stats.properties, EVENT_TRACE_CONTROL_QUERY) == ERROR_SUCCESS;
        std::lock_guard lock(event_mutex);
        if (queried && (stats.properties.EventsLost != events_lost || stats.properties.RealTimeBuffersLost != buffers_lost)) {
            events_lost = stats.properties.EventsLost;
            buffers_lost = stats.properties.RealTimeBuffersLost;
            threads.clear();
            activity.lost();
        }
        if (callback_error.exchange(false)) activity.lost();
        activity.expire_writes(filetime_now());
        LiveTraceSample sample{activity.take(processes, gpu), state, watch_state};
        if (session && last_sample != Clock::time_point{})
            sample.seconds = std::chrono::duration<double>(now - last_sample).count();
        if (session && !queried) sample.activity.partial = true;
        if (session) {
            last_sample = now;
            state = "ok";
        }
        return sample;
    }
};

WindowsLiveTrace::WindowsLiveTrace() : impl_(std::make_unique<Impl>()) {}
WindowsLiveTrace::~WindowsLiveTrace() = default;

void WindowsLiveTrace::demand(bool wanted) {
    std::lock_guard lock(impl_->control_mutex);
    if (wanted == impl_->wanted) return;
    impl_->wanted = wanted;
    if (wanted) impl_->start();
    else impl_->stop();
}

LiveTraceSample WindowsLiveTrace::sample(std::span<const ProcessRow> processes, const ProcessGpuUse* gpu) {
    std::lock_guard lock(impl_->control_mutex);
    return impl_->sample(processes, gpu);
}

LiveFileWatch WindowsLiveTrace::watch(std::string_view path) {
    auto target = watch_path(path);
    if (target.device.empty()) return {"invalid_path"};
    std::lock_guard lock(impl_->control_mutex);
    if (!impl_->session) return {impl_->state};
    if (impl_->watch_state == "watching") return {"busy"};
    {
        std::lock_guard events(impl_->event_mutex);
        impl_->activity.begin_watch();
        impl_->target = std::move(target);
        impl_->watch_since = filetime_now();
        impl_->watch_until = Clock::now() + watch_duration;
    }
    const auto status = impl_->set_watch_flags(true);
    if (status != ERROR_SUCCESS) {
        {
            std::lock_guard events(impl_->event_mutex);
            impl_->target = {};
            impl_->activity.end_watch();
        }
        // An update may have partly succeeded. Stop file delivery before returning an error.
        if (impl_->set_watch_flags(false) != ERROR_SUCCESS) {
            impl_->stop();
            if (impl_->wanted) impl_->start();
        }
        return {"unavailable", status};
    }
    impl_->watch_state = "watching";
    return {impl_->watch_state};
}

void WindowsLiveTrace::cancel_watch() {
    std::lock_guard lock(impl_->control_mutex);
    impl_->end_watch("cancelled");
}

}  // namespace pc::platform
