#pragma once

// The pipe-independent heart of the IPC layer: who is connected, what each client subscribed
// to, and what is waiting to be sent to each one. The pipe server (Windows) feeds it bytes and
// drains its queues; tests drive it directly.
//
// Rules:
// - The first message must be "hello" with our protocol version, or the client is disconnected.
// - Events are "latest value wins": if an event for a topic is still waiting for a slow client,
//   the new one replaces it in place. So a client's queue never holds more than one event per
//   topic, and a slow window gets the newest reading instead of a growing backlog.
// - Responses and errors are never dropped. A client that lets more than max_queued of them pile
//   up is disconnected.
// Thread-safe: publish() is called by a worker thread, everything else by the pipe thread.

#include "ipc/protocol.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pc::ipc {

using ClientId = std::uint32_t;

// Answers a request: returns the data, or throws RequestError for a failed request.
using RequestHandler = std::function<nlohmann::json(const std::string& method, const nlohmann::json& params)>;

struct RequestError {
    std::string code;
    std::string message;
};

class Hub {
public:
    Hub(std::vector<std::string> topics, std::vector<std::string> methods, RequestHandler handler,
        std::size_t max_queued = 32);

    void add_client(ClientId id);
    void remove_client(ClientId id);
    std::size_t client_count() const;

    // One complete message from a client (already unframed).
    void on_message(ClientId id, std::string_view text);

    // Queue an event for every client subscribed to `topic`.
    void publish(const std::string& topic, const nlohmann::json& data);
    bool has_subscribers(const std::string& topic) const;

    // The next message to send to this client (unframed), or nullopt if nothing is waiting.
    std::optional<std::string> next_outgoing(ClientId id);
    bool has_outgoing(ClientId id) const;

    // True once the client broke a rule; the pipe server should close it after sending what's queued.
    bool should_disconnect(ClientId id) const;

    // Called (outside the lock) whenever something new is queued, so the pipe thread can wake up.
    void set_wake(std::function<void()> wake);

    const std::vector<std::string>& topics() const { return topics_; }

private:
    struct Outgoing {
        std::string topic;  // empty for responses and errors
        std::string text;
    };
    struct Client {
        bool greeted = false;
        bool disconnect = false;
        std::set<std::string> subscriptions;
        std::deque<Outgoing> queue;
        std::size_t replies = 0;  // responses/errors waiting in `queue`
    };

    void queue_reply_locked(Client& c, std::string text);
    bool known_topic(const std::string& t) const;

    std::vector<std::string> topics_;
    std::vector<std::string> methods_;
    RequestHandler handler_;
    std::size_t max_queued_;

    mutable std::mutex mutex_;
    std::map<ClientId, Client> clients_;
    std::map<std::string, std::uint64_t> seq_;
    std::function<void()> wake_;
};

}  // namespace pc::ipc
