#pragma once

#include "platform/unique_handle.h"

#ifdef _WIN32

// The notification-area (tray) icon. Lives in the service so it shows whenever the service runs,
// with or without the window open. One thread, asleep in GetMessage until the user clicks the icon
// or stop() posts it a message.
//
// Batch 10 note: a real Windows service runs in session 0, which has no desktop, so it can't show
// an icon. Then the icon moves into a tiny helper started at logon. Until then it lives here.

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace pc::platform {

class TrayIcon {
public:
    struct Actions {
        std::function<void()> open_window;
        std::function<void()> stop_service;
    };
    using Logger = std::function<void(const std::string&)>;

    TrayIcon(Actions actions, Logger log);
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    void start();
    void stop();

private:

    Actions actions_;
    Logger log_;
    std::jthread thread_;
    std::atomic<void*> window_{nullptr};  // HWND, set by the thread once its window exists
};

// True if this process runs elevated (as administrator).
bool process_is_elevated();

// Starts `exe` (with optional `args`) as a normal child process: no handles inherited, normal
// priority, and OUTSIDE this process's Job Object, so the window doesn't inherit the service's
// 150 MB / 20% CPU limits (it needs more, and would start as a black window). Returns the
// process handle, or an empty handle on failure (GetLastError tells why).
UniqueHandle start_program(const std::wstring& exe, const std::wstring& args = {});

// start_program, dropping the handle. Returns false on failure.
bool launch_program(const std::wstring& exe);

}  // namespace pc::platform

#endif  // _WIN32
