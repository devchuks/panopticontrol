#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace pc {

// A one-shot "please stop" flag that threads can wait on without polling.
// The first request wins and keeps its exit code; later requests are ignored.
class StopSignal {
public:
    void request(int exit_code) {
        {
            std::lock_guard lock(mutex_);
            if (requested_) {
                return;
            }
            requested_ = true;
            exit_code_ = exit_code;
        }
        cv_.notify_all();
    }

    // Blocks until request() is called, then returns its exit code.
    int wait() {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [this] { return requested_; });
        return exit_code_;
    }

    // Like wait(), but gives up after `timeout`. Returns true if stop was requested.
    template <class Rep, class Period>
    bool wait_for(std::chrono::duration<Rep, Period> timeout) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [this] { return requested_; });
    }

    bool requested() const {
        std::lock_guard lock(mutex_);
        return requested_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool requested_ = false;
    int exit_code_ = 0;
};

}  // namespace pc
