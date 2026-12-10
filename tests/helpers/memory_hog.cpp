// Test helper: memory_hog <cap_mb> <alloc_mb> [spawn]
// With "spawn": put itself under the cap, then start a copy of itself through start_program
// (the way the tray starts the window) that allocates alloc_mb with no cap of its own, and
// return the copy's exit code. 0 means the copy escaped the parent's job, as the window must.
// Puts itself under a Job Object memory cap of cap_mb (the same function the app uses), then
// allocates alloc_mb in 1 MB blocks, writing to each so the memory is really used.
// Exit codes: 0 = allocated everything, 3 (over_budget) = Windows refused the memory,
// 4 (limits_failed) = couldn't set up the cap, 1 = bad arguments.

#include "core/exit_codes.h"
#include "platform/platform.h"
#ifdef _WIN32
#include "platform/tray_win.h"
#include <windows.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) {
        std::fputs("usage: memory_hog <cap_mb> <alloc_mb> [spawn]\n", stderr);
        return pc::exit_code::error;
    }
    const std::uint64_t mib = 1024ull * 1024ull;
    const std::uint64_t cap_mb = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t alloc_mb = std::strtoull(argv[2], nullptr, 10);

    if (cap_mb > 0) {
        const pc::platform::JobReport report =
            pc::platform::apply_job_limits({cap_mb * mib, 0, false});
        if (!report.assigned || !report.memory_capped) {
            std::fprintf(stderr, "memory_hog: %s\n", report.errors.c_str());
            return pc::exit_code::limits_failed;
        }
    }

#ifdef _WIN32
    if (argc == 4) {
        wchar_t self[MAX_PATH];
        if (GetModuleFileNameW(nullptr, self, MAX_PATH) == 0) {
            return pc::exit_code::error;
        }
        const auto child = pc::platform::start_program(self, L"0 " + std::to_wstring(alloc_mb));
        if (!child || WaitForSingleObject(child.get(), 60'000) != WAIT_OBJECT_0) {
            return pc::exit_code::error;
        }
        DWORD code = 0;
        GetExitCodeProcess(child.get(), &code);
        return static_cast<int>(code);
    }
#endif

    std::vector<std::unique_ptr<char[]>> blocks;
    try {
        blocks.reserve(static_cast<std::size_t>(alloc_mb));
        for (std::uint64_t i = 0; i < alloc_mb; ++i) {
            // make_unique<char[]> zero-fills, so every page is touched.
            blocks.push_back(std::make_unique<char[]>(static_cast<std::size_t>(mib)));
        }
    } catch (const std::bad_alloc&) {
        std::fprintf(stderr, "memory_hog: refused after %zu MB\n", blocks.size());
        return pc::exit_code::over_budget;
    }
    return pc::exit_code::ok;
}
