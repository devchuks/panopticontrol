// Test helper: memory_hog <cap_mb> <alloc_mb>
// Puts itself under a Job Object memory cap of cap_mb (the same function the app uses), then
// allocates alloc_mb in 1 MB blocks, writing to each so the memory is really used.
// Exit codes: 0 = allocated everything, 3 (over_budget) = Windows refused the memory,
// 4 (limits_failed) = couldn't set up the cap, 1 = bad arguments.

#include "core/exit_codes.h"
#include "platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fputs("usage: memory_hog <cap_mb> <alloc_mb>\n", stderr);
        return pc::exit_code::error;
    }
    const std::uint64_t mib = 1024ull * 1024ull;
    const std::uint64_t cap_mb = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t alloc_mb = std::strtoull(argv[2], nullptr, 10);

    const pc::platform::JobReport report =
        pc::platform::apply_job_limits({cap_mb * mib, 0, false});
    if (!report.assigned || !report.memory_capped) {
        std::fprintf(stderr, "memory_hog: %s\n", report.errors.c_str());
        return pc::exit_code::limits_failed;
    }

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
