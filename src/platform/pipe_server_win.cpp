#include "platform/pipe_server_win.h"

#include "ipc/protocol.h"
#include "platform/pipe_security_win.h"
#include "platform/unique_handle.h"

#include <algorithm>
#include <vector>

namespace pc::platform {

namespace {

constexpr DWORD buffer_bytes = 64 * 1024;
constexpr std::size_t max_write_batch = 256 * 1024;

UniqueHandle make_event(bool manual_reset) {
    return UniqueHandle(CreateEventW(nullptr, manual_reset, FALSE, nullptr));
}

std::string win_error(const char* what) {
    return std::string(what) + " failed (error " + std::to_string(GetLastError()) + ")";
}

}  // namespace

struct PipeServer::Impl {
    struct Client {
        ipc::ClientId id = 0;
        UniqueHandle pipe;
        UniqueHandle read_event = make_event(true);
        UniqueHandle write_event = make_event(true);
        OVERLAPPED read_ov{};
        OVERLAPPED write_ov{};
        std::vector<char> read_buf = std::vector<char>(buffer_bytes);
        std::string write_buf;
        ipc::FrameReader reader;
        bool reading = false;
        bool writing = false;
        bool verified = false;  // passed the identity check (after its first message)
        bool dead = false;
        std::chrono::steady_clock::time_point connected_at;
    };

    Impl(ipc::Hub& h, PipeServerConfig c, Logger l) : hub(h), config(std::move(c)), log(std::move(l)) {}

    ipc::Hub& hub;
    PipeServerConfig config;
    Logger log;

    std::wstring user_sid;
    UniqueSecurityDescriptor security;
    UniqueHandle stop_event = make_event(true);
    UniqueHandle wake_event = make_event(false);

    UniqueHandle listener;
    UniqueHandle connect_event = make_event(true);
    OVERLAPPED connect_ov{};
    bool listening = false;
    bool connected_early = false;  // a client connected before ConnectNamedPipe was called
    std::chrono::steady_clock::time_point retry_listen_at{};

    std::vector<std::unique_ptr<Client>> clients;
    ipc::ClientId next_id = 1;

    UniqueHandle create_instance(bool first) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), security.get(), FALSE};
        DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
        if (first) {
            // Fails if the name already exists: stops another program from creating the pipe
            // first and pretending to be us ("pipe squatting").
            open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
        }
        const DWORD pipe_mode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
        // One instance more than max_clients: the spare is the one waiting for the next client.
        return UniqueHandle(CreateNamedPipeW(config.name.c_str(), open_mode, pipe_mode, config.max_clients + 1,
                                             buffer_bytes, buffer_bytes, 0, &sa));
    }

    // Starts waiting for the next client on `listener`.
    void listen() {
        connect_ov = OVERLAPPED{};
        connect_ov.hEvent = connect_event.get();
        connected_early = false;
        if (ConnectNamedPipe(listener.get(), &connect_ov)) {
            connected_early = true;
            SetEvent(connect_event.get());
        } else if (const DWORD e = GetLastError(); e == ERROR_PIPE_CONNECTED) {
            connected_early = true;
            SetEvent(connect_event.get());
        } else if (e != ERROR_IO_PENDING) {
            log("pipe: " + win_error("ConnectNamedPipe"));
            listener.reset();
            retry_listen_at = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            return;
        }
        listening = true;
    }

    // Keeps one instance waiting for a client while there is room for one more.
    void ensure_listener() {
        if (listening || clients.size() >= config.max_clients) {
            return;
        }
        if (std::chrono::steady_clock::now() < retry_listen_at) {
            return;
        }
        if (!listener) {
            listener = create_instance(false);
            if (!listener) {
                log("pipe: " + win_error("CreateNamedPipe"));
                retry_listen_at = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                return;
            }
        }
        listen();
    }

    void on_connected() {
        listening = false;
        DWORD ignored = 0;
        if (!connected_early && !GetOverlappedResult(listener.get(), &connect_ov, &ignored, FALSE)) {
            log("pipe: " + win_error("connect"));
            listener.reset();
            ensure_listener();
            return;
        }
        auto c = std::make_unique<Client>();
        c->id = next_id++;
        c->pipe = std::move(listener);
        c->connected_at = std::chrono::steady_clock::now();
        hub.add_client(c->id);
        Client& ref = *c;
        clients.push_back(std::move(c));
        start_read(ref);
        ensure_listener();
    }

    void start_read(Client& c) {
        if (c.dead || c.reading) {
            return;
        }
        c.read_ov = OVERLAPPED{};
        c.read_ov.hEvent = c.read_event.get();
        // Overlapped ReadFile signals the event whether it finishes now or later, so both
        // cases are handled in on_read().
        if (ReadFile(c.pipe.get(), c.read_buf.data(), buffer_bytes, nullptr, &c.read_ov) ||
            GetLastError() == ERROR_IO_PENDING) {
            c.reading = true;
        } else {
            c.dead = true;
        }
    }

    void on_read(Client& c) {
        c.reading = false;
        DWORD n = 0;
        if (!GetOverlappedResult(c.pipe.get(), &c.read_ov, &n, FALSE)) {
            c.dead = true;  // usually ERROR_BROKEN_PIPE: the client went away
            return;
        }
        c.reader.feed(c.read_buf.data(), n);
        while (auto message = c.reader.next()) {
            if (!c.verified) {
                std::string why;
                if (!pipe_client_allowed(c.pipe.get(), user_sid, why)) {
                    log("pipe: refused a client: " + why);
                    c.dead = true;
                    return;
                }
                c.verified = true;
            }
            hub.on_message(c.id, *message);
        }
        if (c.reader.failed()) {
            log("pipe: client " + std::to_string(c.id) + " sent an oversized message; disconnected");
            c.dead = true;
            return;
        }
        start_read(c);
    }

    // Sends whatever the Hub has queued for this client, a batch at a time.
    void pump(Client& c) {
        if (c.dead || c.writing) {
            return;
        }
        c.write_buf.clear();
        while (c.write_buf.size() < max_write_batch) {
            auto message = hub.next_outgoing(c.id);
            if (!message) {
                break;
            }
            c.write_buf += ipc::encode_frame(*message);
        }
        if (c.write_buf.empty()) {
            if (hub.should_disconnect(c.id)) {
                c.dead = true;  // everything it was owed (e.g. the error) has been written
            }
            return;
        }
        c.write_ov = OVERLAPPED{};
        c.write_ov.hEvent = c.write_event.get();
        if (WriteFile(c.pipe.get(), c.write_buf.data(), static_cast<DWORD>(c.write_buf.size()), nullptr,
                      &c.write_ov) ||
            GetLastError() == ERROR_IO_PENDING) {
            c.writing = true;
        } else {
            c.dead = true;
        }
    }

    void on_written(Client& c) {
        c.writing = false;
        DWORD n = 0;
        if (!GetOverlappedResult(c.pipe.get(), &c.write_ov, &n, FALSE) || n != c.write_buf.size()) {
            c.dead = true;
            return;
        }
        pump(c);
    }

    // Cancels any I/O still in flight and waits for it, so the OVERLAPPED and buffers can be freed.
    static void cancel_and_wait(HANDLE h, OVERLAPPED& ov, bool& pending) {
        if (!pending) {
            return;
        }
        CancelIoEx(h, &ov);
        DWORD ignored = 0;
        GetOverlappedResult(h, &ov, &ignored, TRUE);
        pending = false;
    }

    void close_dead() {
        bool any = false;
        for (auto& c : clients) {
            if (!c->dead) {
                continue;
            }
            any = true;
            cancel_and_wait(c->pipe.get(), c->read_ov, c->reading);
            cancel_and_wait(c->pipe.get(), c->write_ov, c->writing);
            hub.remove_client(c->id);
        }
        if (!any) {
            return;
        }
        // Make sure a listening instance exists before the last client instance closes, so the
        // pipe name never disappears (another program could then claim it).
        const auto alive = std::count_if(clients.begin(), clients.end(), [](const auto& c) { return !c->dead; });
        if (!listening && static_cast<std::size_t>(alive) < config.max_clients) {
            listener = create_instance(false);
            if (listener) {
                listen();
            }
        }
        // CloseHandle (not DisconnectNamedPipe) so the client can still read what was written.
        std::erase_if(clients, [](const auto& c) { return c->dead; });
    }

    DWORD wait_timeout() const {
        const auto now = std::chrono::steady_clock::now();
        auto soonest = std::chrono::steady_clock::time_point::max();
        for (const auto& c : clients) {
            if (!c->verified) {
                soonest = std::min(soonest, c->connected_at + config.hello_timeout);
            }
        }
        if (!listening && clients.size() < config.max_clients) {
            soonest = std::min(soonest, retry_listen_at);
        }
        if (soonest == std::chrono::steady_clock::time_point::max()) {
            return INFINITE;
        }
        if (soonest <= now) {
            return 0;
        }
        const auto ms = std::chrono::ceil<std::chrono::milliseconds>(soonest - now).count();
        return static_cast<DWORD>(std::min<long long>(ms, 60'000));
    }

    void run() {
        enum class Kind { stop, wake, connect, read, write };
        struct Slot {
            Kind kind;
            Client* client;
        };
        std::vector<HANDLE> handles;
        std::vector<Slot> slots;
        for (;;) {
            handles.clear();
            slots.clear();
            handles.push_back(stop_event.get());
            slots.push_back({Kind::stop, nullptr});
            handles.push_back(wake_event.get());
            slots.push_back({Kind::wake, nullptr});
            if (listening) {
                handles.push_back(connect_event.get());
                slots.push_back({Kind::connect, nullptr});
            }
            for (auto& c : clients) {
                if (c->reading) {
                    handles.push_back(c->read_event.get());
                    slots.push_back({Kind::read, c.get()});
                }
                if (c->writing) {
                    handles.push_back(c->write_event.get());
                    slots.push_back({Kind::write, c.get()});
                }
            }

            const DWORD r = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE,
                                                   wait_timeout());
            if (r == WAIT_FAILED) {
                log("pipe: " + win_error("WaitForMultipleObjects"));
                break;
            }
            if (r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + handles.size()) {
                const Slot& s = slots[r - WAIT_OBJECT_0];
                if (s.kind == Kind::stop) {
                    break;
                }
                if (s.kind == Kind::connect) {
                    on_connected();
                } else if (s.kind == Kind::read) {
                    on_read(*s.client);
                } else if (s.kind == Kind::write) {
                    on_written(*s.client);
                }
            }

            const auto now = std::chrono::steady_clock::now();
            for (auto& c : clients) {
                if (!c->verified && now >= c->connected_at + config.hello_timeout) {
                    log("pipe: client " + std::to_string(c->id) + " sent nothing in time; disconnected");
                    c->dead = true;
                }
                pump(*c);
            }
            close_dead();
            ensure_listener();
        }

        // Shutting down: stop all I/O before the buffers go away.
        for (auto& c : clients) {
            c->dead = true;
        }
        listening = false;
        if (listener) {
            CancelIoEx(listener.get(), &connect_ov);
            DWORD ignored = 0;
            GetOverlappedResult(listener.get(), &connect_ov, &ignored, TRUE);
        }
        for (auto& c : clients) {
            cancel_and_wait(c->pipe.get(), c->read_ov, c->reading);
            cancel_and_wait(c->pipe.get(), c->write_ov, c->writing);
            hub.remove_client(c->id);
        }
        clients.clear();
        listener.reset();
    }
};

PipeServer::PipeServer(ipc::Hub& hub, PipeServerConfig config, Logger log)
    : impl_(std::make_unique<Impl>(hub, std::move(config), std::move(log))) {}

PipeServer::~PipeServer() { stop(); }

bool PipeServer::start(std::string& error) {
    Impl& s = *impl_;
    if (!s.stop_event || !s.wake_event || !s.connect_event) {
        error = win_error("CreateEvent");
        return false;
    }
    s.user_sid = current_user_sid();
    s.security = make_pipe_security(s.user_sid);
    if (!s.security) {
        error = win_error("building the pipe's security descriptor");
        return false;
    }
    s.listener = s.create_instance(true);
    if (!s.listener) {
        const DWORD e = GetLastError();
        error = e == ERROR_ACCESS_DENIED || e == ERROR_PIPE_BUSY
                    ? "another program already has a pipe with this name"
                    : win_error("CreateNamedPipe");
        return false;
    }
    s.listen();
    HANDLE wake = s.wake_event.get();
    s.hub.set_wake([wake] { SetEvent(wake); });
    thread_ = std::jthread([this] { impl_->run(); });
    return true;
}

void PipeServer::stop() {
    if (!thread_.joinable()) {
        return;
    }
    impl_->hub.set_wake(nullptr);
    SetEvent(impl_->stop_event.get());
    thread_.join();
}

}  // namespace pc::platform
