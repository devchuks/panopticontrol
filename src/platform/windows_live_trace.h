#pragma once

#include "core/live_activity.h"

#include <functional>
#include <memory>
#include <string_view>

struct _EVENT_RECORD;
struct _EVENT_TRACE_PROPERTIES;

namespace pc::platform {

enum class TraceEventKind { sent, received, disk_read, disk_written, thread_start, thread_end };

struct LiveTraceEvent {
    TraceEventKind kind;
    std::uint64_t at;
    std::uint32_t subject;  // PID for network, issuing TID for disk, TID for thread events.
    std::uint32_t pid = 0;  // Owner in a thread start/rundown record.
    std::uint32_t bytes = 0;
};

std::optional<LiveTraceEvent> decode_live_event(const _EVENT_RECORD&, std::uint64_t qpc_frequency);

using LiveTraceControl = std::function<unsigned long(_EVENT_TRACE_PROPERTIES&, unsigned long)>;
unsigned long update_live_file_events(bool enabled, const LiveTraceControl& control);

struct LiveTraceSample {
    LiveSample activity;
    std::string_view state;
    std::string_view watch;
    double seconds = 0;
};

struct LiveFileWatch {
    std::string_view state;
    std::optional<unsigned long> win32_error{};
};

class WindowsLiveTrace {
public:
    WindowsLiveTrace();
    ~WindowsLiveTrace();
    WindowsLiveTrace(const WindowsLiveTrace&) = delete;
    WindowsLiveTrace& operator=(const WindowsLiveTrace&) = delete;

    void demand(bool wanted);
    LiveTraceSample sample(std::span<const ProcessRow> processes, const ProcessGpuUse* gpu);
    LiveFileWatch watch(std::string_view path);
    void cancel_watch();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pc::platform
