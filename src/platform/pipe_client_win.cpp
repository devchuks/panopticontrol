#include "platform/pipe_client_win.h"

#include <thread>
#include <vector>

namespace pc::platform {

std::optional<PipeClient> PipeClient::connect(const std::wstring& name, DWORD& error,
                                              std::chrono::milliseconds wait) {
    const auto deadline = std::chrono::steady_clock::now() + wait;
    for (;;) {
        // SECURITY_IDENTIFICATION: the server may check who we are but can't act as us.
        HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            error = 0;
            return PipeClient(UniqueHandle(h));
        }
        error = GetLastError();
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (error != ERROR_PIPE_BUSY || left.count() <= 0) {
            return std::nullopt;
        }
        // Sleeps until an instance is free (or the time is up), then tries again.
        if (!WaitNamedPipeW(name.c_str(), static_cast<DWORD>(left.count()))) {
            const DWORD e = GetLastError();
            error = e == ERROR_SEM_TIMEOUT ? static_cast<DWORD>(ERROR_PIPE_BUSY) : e;
            return std::nullopt;
        }
    }
}

bool PipeClient::send(const std::string& message) {
    const std::string frame = ipc::encode_frame(message);
    DWORD written = 0;
    return WriteFile(pipe_.get(), frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr) &&
           written == frame.size();
}

std::optional<std::string> PipeClient::receive(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::vector<char> buf(64 * 1024);
    for (;;) {
        if (auto message = reader_.next()) {
            return message;
        }
        if (closed_) {
            return std::nullopt;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(pipe_.get(), nullptr, 0, nullptr, &available, nullptr)) {
            closed_ = true;  // broken pipe: the server closed its end
            continue;        // but hand out anything already buffered first
        }
        if (available > 0) {
            DWORD n = 0;
            if (!ReadFile(pipe_.get(), buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr)) {
                closed_ = true;
                continue;
            }
            reader_.feed(buf.data(), n);
            continue;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::nullopt;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

std::wstring PipeClient::server_program() const {
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe_.get(), &pid)) {
        return {};
    }
    UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) {
        return {};
    }
    wchar_t path[MAX_PATH];
    DWORD size = MAX_PATH;
    if (!QueryFullProcessImageNameW(process.get(), 0, path, &size)) {
        return {};
    }
    return std::wstring(path, size);
}

}  // namespace pc::platform
