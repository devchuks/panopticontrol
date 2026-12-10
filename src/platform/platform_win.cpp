// Windows implementation of platform.h.

#include "platform/platform.h"
#include "platform/unique_handle.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <mutex>
#include <string>

namespace pc::platform {

namespace {

std::wstring widen_ascii(std::string_view s) {
    return std::wstring(s.begin(), s.end());
}

std::string last_error_text(const char* what) {
    return std::string(what) + " failed (Windows error " + std::to_string(GetLastError()) + ")";
}

std::uint64_t filetime_to_u64(const FILETIME& ft) {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

}  // namespace

// ---------------------------------------------------------------- single instance

struct SingleInstanceLock::Impl {
    UniqueHandle mutex;
};

SingleInstanceLock::SingleInstanceLock(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SingleInstanceLock::~SingleInstanceLock() = default;

std::unique_ptr<SingleInstanceLock> SingleInstanceLock::try_acquire(std::string_view name) {
    // "Local\" = visible to this sign-in session only. Becomes "Global\" when the app turns into a
    // real Windows service (batch 10), because services run in a different session.
    const std::wstring full_name = L"Local\\" + widen_ascii(name);
    UniqueHandle mutex(CreateMutexW(nullptr, FALSE, full_name.c_str()));
    // If the name already exists, CreateMutexW still returns a handle, plus ERROR_ALREADY_EXISTS.
    // Read GetLastError before anything else can overwrite it.
    const DWORD error = GetLastError();
    if (!mutex || error == ERROR_ALREADY_EXISTS) {
        return nullptr;  // `mutex` closes its handle here
    }
    auto impl = std::make_unique<Impl>();
    impl->mutex = std::move(mutex);
    return std::unique_ptr<SingleInstanceLock>(new SingleInstanceLock(std::move(impl)));
}

// ---------------------------------------------------------------- job object

JobReport apply_job_limits(const JobLimits& limits) {
    // Kept open for the life of the process. The job would outlive this handle anyway while the
    // process is inside it, but holding it makes that explicit.
    static UniqueHandle job;
    JobReport report;

    if (job) {
        report.errors = "job limits already applied";
        return report;
    }
    job.reset(CreateJobObjectW(nullptr, nullptr));  // unnamed: no other program can open it
    if (!job) {
        report.errors = last_error_text("CreateJobObjectW");
        return report;
    }

    {
        // BREAKAWAY_OK: the one program the service starts on purpose (the window, via
        // start_program) may leave the job. Without it the window would inherit the service's
        // limits. Children started without CREATE_BREAKAWAY_FROM_JOB still stay inside.
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext{};
        ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        if (limits.process_memory_bytes > 0) {
            ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
            ext.ProcessMemoryLimit = static_cast<SIZE_T>(limits.process_memory_bytes);
        }
        if (SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &ext,
                                    sizeof ext)) {
            report.memory_capped = limits.process_memory_bytes > 0;
        } else {
            report.errors += last_error_text("memory limit") + "; ";
        }
    }

    if (limits.cpu_hard_cap_percent > 0) {
        JOBOBJECT_CPU_RATE_CONTROL_INFORMATION cpu{};
        cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
        // CpuRate is in hundredths of a percent of ALL logical processors: 20% -> 2000.
        cpu.CpuRate = static_cast<DWORD>(limits.cpu_hard_cap_percent) * 100;
        if (SetInformationJobObject(job.get(), JobObjectCpuRateControlInformation, &cpu,
                                    sizeof cpu)) {
            report.cpu_capped = true;
        } else {
            report.errors += last_error_text("CPU rate limit") + "; ";
        }
    }

    // Limits are set first, then the process joins, so there's no moment without them.
    // Windows 8+ allows nested jobs, so this works even if a terminal already put us in one.
    if (AssignProcessToJobObject(job.get(), GetCurrentProcess())) {
        report.assigned = true;
    } else {
        report.errors += last_error_text("AssignProcessToJobObject") + "; ";
    }

    if (limits.below_normal_priority &&
        !SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS)) {
        report.errors += last_error_text("SetPriorityClass") + "; ";
    }
    return report;
}

// ---------------------------------------------------------------- own usage

ProcessSample sample_own_process() {
    ProcessSample s;
    const HANDLE self = GetCurrentProcess();  // pseudo-handle: nothing to close

    PROCESS_MEMORY_COUNTERS_EX mem{};
    if (GetProcessMemoryInfo(self, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof mem)) {
        s.private_bytes = mem.PrivateUsage;
    }

    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(self, &created, &exited, &kernel, &user)) {
        s.cpu_time_100ns = filetime_to_u64(kernel) + filetime_to_u64(user);
    }

    DWORD handles = 0;
    if (GetProcessHandleCount(self, &handles)) {
        s.handles = handles;
    }

    // Count our threads from a snapshot of all threads on the system (fine once a minute).
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (snap) {
        const DWORD pid = GetCurrentProcessId();
        THREADENTRY32 te{};
        te.dwSize = sizeof te;
        for (BOOL ok = Thread32First(snap.get(), &te); ok; ok = Thread32Next(snap.get(), &te)) {
            if (te.th32OwnerProcessID == pid) {
                ++s.threads;
            }
        }
    }
    return s;
}

unsigned logical_cpu_count() {
    const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n > 0 ? static_cast<unsigned>(n) : 1u;
}

// ---------------------------------------------------------------- stop handler

namespace {

std::function<void()> g_on_stop;
std::function<void()> g_wait_for_cleanup;

BOOL WINAPI console_handler(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        g_on_stop();
        return TRUE;  // handled: main() cleans up and exits normally
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        // Windows ends the process shortly after this returns, so wait for cleanup here.
        g_on_stop();
        g_wait_for_cleanup();
        return TRUE;
    default:
        return FALSE;
    }
}

}  // namespace

void install_stop_handler(std::function<void()> on_stop, std::function<void()> wait_for_cleanup) {
    static std::once_flag once;
    std::call_once(once, [&] {
        g_on_stop = std::move(on_stop);
        g_wait_for_cleanup = std::move(wait_for_cleanup);
        SetConsoleCtrlHandler(console_handler, TRUE);
    });
}

}  // namespace pc::platform
