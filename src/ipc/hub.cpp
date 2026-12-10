#include "ipc/hub.h"

#include <algorithm>
#include <exception>

namespace pc::ipc {

Hub::Hub(std::vector<std::string> topics, std::vector<std::string> methods, RequestHandler handler,
         std::size_t max_queued)
    : topics_(std::move(topics)),
      methods_(std::move(methods)),
      handler_(std::move(handler)),
      max_queued_(max_queued) {}

void Hub::set_wake(std::function<void()> wake) {
    std::lock_guard lock(mutex_);
    wake_ = std::move(wake);
}

void Hub::add_client(ClientId id) {
    std::lock_guard lock(mutex_);
    clients_[id] = Client{};
}

void Hub::remove_client(ClientId id) {
    std::lock_guard lock(mutex_);
    clients_.erase(id);
}

std::size_t Hub::client_count() const {
    std::lock_guard lock(mutex_);
    return clients_.size();
}

bool Hub::known_topic(const std::string& t) const {
    return std::find(topics_.begin(), topics_.end(), t) != topics_.end();
}

void Hub::queue_reply_locked(Client& c, std::string text) {
    c.queue.push_back({std::string(), std::move(text)});
    if (++c.replies > max_queued_) {
        c.disconnect = true;  // it isn't reading its replies
    }
}

void Hub::on_message(ClientId id, std::string_view text) {
    std::function<void()> wake;
    {
        std::unique_lock lock(mutex_);
        const auto it = clients_.find(id);
        if (it == clients_.end()) {
            return;
        }
        Client& c = it->second;
        if (c.disconnect) {
            return;
        }

        ParseError error;
        const auto msg = parse_client_message(text, error);
        if (!msg) {
            queue_reply_locked(c, error_message(error.code, error.message));
            c.disconnect = true;  // malformed input: tell it why, then hang up
        } else if (!c.greeted && msg->type != ClientMessageType::hello) {
            queue_reply_locked(c, error_message("hello_required", "the first message must be hello"));
            c.disconnect = true;
        } else {
            switch (msg->type) {
            case ClientMessageType::hello:
                if (msg->version != protocol_version) {
                    queue_reply_locked(c, error_message("unsupported_version",
                                                        "this service speaks protocol version " +
                                                            std::to_string(protocol_version)));
                    c.disconnect = true;
                } else {
                    c.greeted = true;
                    queue_reply_locked(c, welcome_message(topics_, methods_));
                }
                break;
            case ClientMessageType::subscribe:
                for (const auto& t : msg->topics) {
                    if (known_topic(t)) {
                        c.subscriptions.insert(t);
                    } else {
                        // Not fatal: a newer window may ask for a topic this service doesn't have.
                        queue_reply_locked(c, error_message("unknown_topic", "no topic named \"" + t + "\""));
                    }
                }
                break;
            case ClientMessageType::unsubscribe:
                for (const auto& t : msg->topics) {
                    c.subscriptions.erase(t);
                    // Drop a waiting event for it, the client said it doesn't want it any more.
                    std::erase_if(c.queue, [&](const Outgoing& o) { return o.topic == t; });
                }
                break;
            case ClientMessageType::request: {
                const bool known =
                    std::find(methods_.begin(), methods_.end(), msg->method) != methods_.end();
                if (!known) {
                    queue_reply_locked(c, response_error(msg->id, "unknown_method",
                                                         "no method named \"" + msg->method + "\""));
                    break;
                }
                // Run the handler without holding the lock (it may take a moment).
                const ClientMessage request = *msg;
                lock.unlock();
                std::string reply;
                try {
                    reply = response_ok(request.id, handler_(request.method, request.params));
                } catch (const RequestError& e) {
                    reply = response_error(request.id, e.code, e.message);
                } catch (const std::exception& e) {
                    reply = response_error(request.id, "internal", e.what());
                }
                lock.lock();
                const auto again = clients_.find(id);
                if (again == clients_.end()) {
                    return;  // it left while we were answering
                }
                queue_reply_locked(again->second, std::move(reply));
                break;
            }
            }
        }
        wake = wake_;
    }
    if (wake) {
        wake();
    }
}

void Hub::publish(const std::string& topic, const nlohmann::json& data) {
    std::function<void()> wake;
    {
        std::lock_guard lock(mutex_);
        bool any = false;
        for (auto& [id, c] : clients_) {
            if (c.disconnect || !c.subscriptions.contains(topic)) {
                continue;
            }
            any = true;
        }
        if (!any) {
            return;  // nobody is listening: don't even build the message
        }
        const std::string text = event_message(topic, ++seq_[topic], data);
        for (auto& [id, c] : clients_) {
            if (c.disconnect || !c.subscriptions.contains(topic)) {
                continue;
            }
            const auto waiting = std::find_if(c.queue.begin(), c.queue.end(),
                                              [&](const Outgoing& o) { return o.topic == topic; });
            if (waiting != c.queue.end()) {
                waiting->text = text;  // latest value wins, same place in the queue
            } else {
                c.queue.push_back({topic, text});
            }
        }
        wake = wake_;
    }
    if (wake) {
        wake();
    }
}

bool Hub::has_subscribers(const std::string& topic) const {
    std::lock_guard lock(mutex_);
    for (const auto& [id, c] : clients_) {
        if (!c.disconnect && c.subscriptions.contains(topic)) {
            return true;
        }
    }
    return false;
}

std::optional<std::string> Hub::next_outgoing(ClientId id) {
    std::lock_guard lock(mutex_);
    const auto it = clients_.find(id);
    if (it == clients_.end() || it->second.queue.empty()) {
        return std::nullopt;
    }
    Client& c = it->second;
    Outgoing o = std::move(c.queue.front());
    c.queue.pop_front();
    if (o.topic.empty() && c.replies > 0) {
        --c.replies;
    }
    return std::move(o.text);
}

bool Hub::has_outgoing(ClientId id) const {
    std::lock_guard lock(mutex_);
    const auto it = clients_.find(id);
    return it != clients_.end() && !it->second.queue.empty();
}

bool Hub::should_disconnect(ClientId id) const {
    std::lock_guard lock(mutex_);
    const auto it = clients_.find(id);
    return it == clients_.end() || it->second.disconnect;
}

}  // namespace pc::ipc
