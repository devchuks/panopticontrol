#pragma once

#ifdef _WIN32

// The service end of \\.\pipe\Panopticontrol. One thread, overlapped (asynchronous) I/O:
// it sleeps in WaitForMultipleObjects until a client connects, sends bytes, finishes a write,
// the Hub queues something, or stop() is called. Nothing wakes it on a timer except the
// "say hello within 5 s" deadline of a freshly connected client.

#include "ipc/hub.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace pc::platform {

struct PipeServerConfig {
    std::wstring name = L"\\\\.\\pipe\\Panopticontrol";
    unsigned max_clients = 4;
    std::chrono::milliseconds hello_timeout{5000};
};

class PipeServer {
public:
    using Logger = std::function<void(const std::string&)>;

    PipeServer(ipc::Hub& hub, PipeServerConfig config, Logger log);
    ~PipeServer();  // stops the thread

    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // Creates the first pipe instance and starts the thread. Returns false (with the reason in
    // `error`) if the pipe can't be created, including when another program already owns the name.
    bool start(std::string& error);
    void stop();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
    std::jthread thread_;
};

}  // namespace pc::platform

#endif  // _WIN32
