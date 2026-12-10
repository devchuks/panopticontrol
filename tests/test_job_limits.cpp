// The batch 0 "done when" test: a process under the app's Job Object memory cap is stopped
// by Windows from going over it, and exits with the over_budget code instead of eating RAM.
// Runs the memory_hog helper as a separate process, because a Job Object can't be undone:
// capping the test runner itself would affect every other test.

#include "core/exit_codes.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#ifdef _WIN32
#include "platform/unique_handle.h"
#include <windows.h>

namespace {

// Runs memory_hog with the given arguments and returns its exit code (-1 if it didn't start).
int run_hog(const std::wstring& args) {
    const std::wstring exe = std::filesystem::path(PANOPTICONTROL_MEMORY_HOG).wstring();
    std::wstring command = L"\"" + exe + L"\" " + args;  // CreateProcessW may modify this buffer

    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &si, &pi)) {
        return -1;
    }
    pc::platform::UniqueHandle process(pi.hProcess);
    pc::platform::UniqueHandle thread(pi.hThread);

    if (WaitForSingleObject(process.get(), 60'000) != WAIT_OBJECT_0) {
        TerminateProcess(process.get(), 99);
        return -2;
    }
    DWORD code = 0;
    GetExitCodeProcess(process.get(), &code);
    return static_cast<int>(code);
}

}  // namespace

TEST(JobLimits, ProcessIsStoppedAtItsMemoryCap) {
    // 64 MB cap, tries to use 256 MB: Windows must refuse, and the process exits with code 3.
    EXPECT_EQ(run_hog(L"64 256"), pc::exit_code::over_budget);
}

TEST(JobLimits, WindowStartedFromTheServiceIsOutsideItsLimits) {
    // The tray starts the window with start_program. Under a 64 MB cap, the started copy must
    // still be able to use 128 MB: it left the job. (This was the "black window" bug.)
    EXPECT_EQ(run_hog(L"64 128 spawn"), pc::exit_code::ok);
}

TEST(JobLimits, ProcessUnderItsCapRunsNormally) {
    // Control case: 16 MB under a 64 MB cap works, so the test above isn't passing by accident.
    EXPECT_EQ(run_hog(L"64 16"), pc::exit_code::ok);
}

#else

TEST(JobLimits, ProcessIsStoppedAtItsMemoryCap) {
    GTEST_SKIP() << "Job Objects are Windows-only; Linux limits come in a later batch";
}

#endif
