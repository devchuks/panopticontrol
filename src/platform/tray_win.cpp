#include "platform/tray_win.h"

#include "platform/unique_handle.h"
#include "resource.h"

#include <future>

#include <shellapi.h>

namespace pc::platform {

namespace {

constexpr UINT tray_message = WM_APP + 1;
constexpr UINT stop_message = WM_APP + 2;
constexpr UINT icon_id = 1;
constexpr UINT_PTR menu_open = 1;
constexpr UINT_PTR menu_stop = 2;
constexpr wchar_t class_name[] = L"Panopticontrol.Tray";

struct State {
    TrayIcon::Actions* actions;
    UINT taskbar_created;  // Explorer broadcasts this after it restarts; re-add the icon then
};

bool add_icon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = icon_id;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = tray_message;
    const auto custom = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    nid.hIcon = custom ? custom : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"Panopticontrol is running");
    const bool added = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    if (custom) {
        DestroyIcon(custom);  // The shell has taken its own copy.
    }
    return added;
}

void remove_icon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = icon_id;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void show_menu(HWND hwnd, State& state) {
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    AppendMenuW(menu, MF_STRING, menu_open, L"Open window");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, menu_stop, L"Stop Panopticontrol");
    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);  // so the menu closes when the user clicks elsewhere
    const auto chosen = static_cast<UINT_PTR>(
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr));
    DestroyMenu(menu);
    if (chosen == menu_open && state.actions->open_window) {
        state.actions->open_window();
    } else if (chosen == menu_stop && state.actions->stop_service) {
        state.actions->stop_service();
    }
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    } else if (state && msg == state->taskbar_created) {
        add_icon(hwnd);
        return 0;
    } else if (msg == tray_message && state) {
        const UINT event = LOWORD(lp);
        if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
            show_menu(hwnd, *state);
        } else if (event == WM_LBUTTONDBLCLK && state->actions->open_window) {
            state->actions->open_window();
        }
        return 0;
    } else if (msg == stop_message) {
        DestroyWindow(hwnd);
        return 0;
    } else if (msg == WM_DESTROY) {
        remove_icon(hwnd);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

TrayIcon::TrayIcon(Actions actions, Logger log) : actions_(std::move(actions)), log_(std::move(log)) {}

TrayIcon::~TrayIcon() { stop(); }

void TrayIcon::start() {
    // The tray uses the service's only window and does not need legacy system-wide hooks.
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY policy{};
    policy.DisableExtensionPoints = 1;
    if (!SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &policy, sizeof(policy))) {
        const auto error = GetLastError();
        log_("tray: could not disable legacy extension points (Windows error " + std::to_string(error) + ")");
    }

    std::promise<void> ready;
    auto created = ready.get_future();
    thread_ = std::jthread([this, &ready] {
        // Everything the thread needs is set up before `ready` is signalled.
        State state{&actions_, RegisterWindowMessageW(L"TaskbarCreated")};
        HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = window_proc;
        wc.hInstance = instance;
        wc.lpszClassName = class_name;
        RegisterClassExW(&wc);  // fails harmlessly if already registered
        // A hidden top-level window (never shown): unlike a message-only window it receives the
        // TaskbarCreated broadcast.
        HWND hwnd = CreateWindowExW(0, class_name, L"Panopticontrol", WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                                    nullptr, instance, &state);
        window_.store(hwnd);
        if (hwnd && !add_icon(hwnd)) {
            log_("tray: could not add the icon (is the taskbar running?)");
        } else if (!hwnd) {
            log_("tray: could not create its window");
        }
        ready.set_value();
        if (!hwnd) {
            return;
        }
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    });
    created.wait();
}

void TrayIcon::stop() {
    if (!thread_.joinable()) {
        return;
    }
    if (auto* hwnd = static_cast<HWND>(window_.load())) {
        PostMessageW(hwnd, stop_message, 0, 0);
    }
    thread_.join();
    window_.store(nullptr);
}

bool process_is_elevated() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) {
        return false;
    }
    UniqueHandle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    return GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size) &&
           elevation.TokenIsElevated != 0;
}

UniqueHandle start_program(const std::wstring& exe, const std::wstring& args) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring command = L"\"" + exe + L"\"";
    if (!args.empty()) {
        command += L" " + args;
    }
    // Without CREATE_BREAKAWAY_FROM_JOB the child joins our job and gets our limits. Without
    // NORMAL_PRIORITY_CLASS it would inherit our below-normal priority.
    DWORD flags = CREATE_BREAKAWAY_FROM_JOB | NORMAL_PRIORITY_CLASS;
    BOOL ok = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr,
                             nullptr, &si, &pi);
    if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
        // An outer job (one we were started in) doesn't allow breakaway. Start it anyway, in the job.
        std::wstring retry = L"\"" + exe + L"\"" + (args.empty() ? L"" : L" " + args);
        ok = CreateProcessW(exe.c_str(), retry.data(), nullptr, nullptr, FALSE, NORMAL_PRIORITY_CLASS,
                            nullptr, nullptr, &si, &pi);
    }
    if (!ok) {
        return UniqueHandle{};
    }
    CloseHandle(pi.hThread);
    return UniqueHandle(pi.hProcess);
}

bool launch_program(const std::wstring& exe) {
    return static_cast<bool>(start_program(exe));
}

}  // namespace pc::platform
