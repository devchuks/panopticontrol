#pragma once

#ifdef _WIN32

// A small blocking client for the service's pipe, used by the tests and the command-line tool.
// (The Flutter window has its own client in Dart.)

#include "ipc/protocol.h"
#include "platform/unique_handle.h"

#include <chrono>
#include <optional>
#include <string>

namespace pc::platform {

class PipeClient {
public:
    // Opens the pipe. If every instance is busy (the server is between clients), waits up to `wait`
    // for one to free up. On failure returns nullopt and sets `error` to the Windows error code
    // (ERROR_PIPE_BUSY if it stayed busy, ERROR_FILE_NOT_FOUND if no server is running).
    static std::optional<PipeClient> connect(const std::wstring& name, DWORD& error,
                                             std::chrono::milliseconds wait = std::chrono::seconds(2));

    bool send(const std::string& message);
    // Waits up to `timeout` for one whole message. nullopt on timeout or if the server hung up.
    std::optional<std::string> receive(std::chrono::milliseconds timeout);
    // True once the server closed its end.
    bool closed() const { return closed_; }

    // Full path of the program on the other end, so a client can check it's the real service.
    std::wstring server_program() const;

    HANDLE handle() const { return pipe_.get(); }

private:
    explicit PipeClient(UniqueHandle pipe) : pipe_(std::move(pipe)) {}
    UniqueHandle pipe_;
    ipc::FrameReader reader_;
    bool closed_ = false;
};

}  // namespace pc::platform

#endif  // _WIN32
