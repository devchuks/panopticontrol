#pragma once

// Everything that talks to the operating system directly sits behind this header.
// platform_win.cpp and platform_linux.cpp implement it; CMake builds the right one.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace pc::platform {

// Holds a system-wide named lock for as long as the object lives.
// Windows: a named mutex. Linux: flock() on a lock file.
class SingleInstanceLock {
public:
    // Returns nullptr if another holder (another copy of the app) already has the lock.
    static std::unique_ptr<SingleInstanceLock> try_acquire(std::string_view name);

    ~SingleInstanceLock();
    SingleInstanceLock(const SingleInstanceLock&) = delete;
    SingleInstanceLock& operator=(const SingleInstanceLock&) = delete;

    struct Impl;  // OS-specific state (public only so the .cpp files can define it)

private:
    explicit SingleInstanceLock(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

struct JobLimits {
    std::uint64_t process_memory_bytes = 0;  // hard cap on private (committed) memory; 0 = none
    int cpu_hard_cap_percent = 0;            // share of the whole machine, 1-100; 0 = none
    bool below_normal_priority = true;
};

struct JobReport {
    bool assigned = false;     // the process is inside the job; required
    bool memory_capped = false;
    bool cpu_capped = false;   // optional: logged as a warning if it fails
    std::string errors;        // empty if everything worked
};

// Puts the CURRENT process into a new Job Object with these limits. Windows then enforces them:
// once private memory reaches the cap, further allocations fail (operator new throws
// std::bad_alloc) instead of the PC running out of RAM. The job lives until the process ends.
// Linux: not implemented until the Linux batch; returns assigned = false.
JobReport apply_job_limits(const JobLimits& limits);

// One raw reading of this process's own resource use.
struct ProcessSample {
    std::uint64_t private_bytes = 0;
    std::uint64_t cpu_time_100ns = 0;  // user + kernel time since the process started
    std::uint32_t handles = 0;         // Linux: open file descriptors
    std::uint32_t threads = 0;
};

ProcessSample sample_own_process();
unsigned logical_cpu_count();

// Calls `on_stop` (once, on a thread the OS provides) when the user presses Ctrl+C,
// closes the console window, or the OS asks the process to end.
// `wait_for_cleanup` is called next and should block until shutdown has finished,
// because Windows ends the process soon after a console-close handler returns.
void install_stop_handler(std::function<void()> on_stop, std::function<void()> wait_for_cleanup);

}  // namespace pc::platform
