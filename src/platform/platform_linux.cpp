// Linux implementation of platform.h. Small on purpose: the real Linux work is a later batch.
// It exists now so the shared code builds and its tests run on Ubuntu in CI.

#include "platform/platform.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

namespace pc::platform {

// ---------------------------------------------------------------- single instance

struct SingleInstanceLock::Impl {
    int fd = -1;
    ~Impl() {
        if (fd >= 0) {
            close(fd);  // closing the file also releases the flock
        }
    }
};

SingleInstanceLock::SingleInstanceLock(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SingleInstanceLock::~SingleInstanceLock() = default;

std::unique_ptr<SingleInstanceLock> SingleInstanceLock::try_acquire(std::string_view name) {
    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    const std::string dir = runtime_dir ? runtime_dir : "/tmp";
    const std::string path = dir + "/" + std::string(name) + ".lock";

    auto impl = std::make_unique<Impl>();
    impl->fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (impl->fd < 0) {
        return nullptr;
    }
    // flock locks belong to one open file description, so a second open() + flock() fails
    // even inside the same process.
    if (flock(impl->fd, LOCK_EX | LOCK_NB) != 0) {
        return nullptr;
    }
    return std::unique_ptr<SingleInstanceLock>(new SingleInstanceLock(std::move(impl)));
}

// ---------------------------------------------------------------- job limits

JobReport apply_job_limits(const JobLimits&) {
    JobReport report;
    report.errors = "resource limits are not implemented on Linux yet (planned: cgroups)";
    return report;
}

// ---------------------------------------------------------------- own usage

ProcessSample sample_own_process() {
    ProcessSample s;
    std::ifstream status("/proc/self/status");
    std::string key;
    while (status >> key) {
        if (key == "RssAnon:") {  // anonymous resident memory, in kB: closest to "private bytes"
            std::uint64_t kb = 0;
            status >> kb;
            s.private_bytes = kb * 1024;
        } else if (key == "Threads:") {
            status >> s.threads;
        }
        status.ignore(4096, '\n');
    }

    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        const auto to_100ns = [](const timeval& tv) {
            return static_cast<std::uint64_t>(tv.tv_sec) * 10'000'000ull +
                   static_cast<std::uint64_t>(tv.tv_usec) * 10ull;
        };
        s.cpu_time_100ns = to_100ns(ru.ru_utime) + to_100ns(ru.ru_stime);
    }

    if (DIR* d = opendir("/proc/self/fd")) {
        while (const dirent* e = readdir(d)) {
            if (e->d_name[0] != '.') {
                ++s.handles;
            }
        }
        closedir(d);
    }
    return s;
}

unsigned logical_cpu_count() {
    const unsigned n = std::thread::hardware_concurrency();
    return n > 0 ? n : 1u;
}

// ---------------------------------------------------------------- stop handler

namespace {

std::function<void()> g_on_stop;

}  // namespace

void install_stop_handler(std::function<void()> on_stop, std::function<void()>) {
    static std::once_flag once;
    std::call_once(once, [&] {
        g_on_stop = std::move(on_stop);
        // Block SIGINT/SIGTERM in every thread, then wait for them on one small thread. Calling
        // g_on_stop from a real signal handler would not be safe (it locks a mutex).
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGINT);
        sigaddset(&set, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &set, nullptr);
        std::thread([set] {
            int sig = 0;
            sigwait(&set, &sig);
            g_on_stop();
        }).detach();
    });
}

}  // namespace pc::platform
