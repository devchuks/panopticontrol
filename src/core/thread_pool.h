#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace pc {

class ThreadPool {
public:
    ThreadPool(std::size_t workers, std::size_t queue_capacity);
    ~ThreadPool();

    // A full or closed queue rejects work immediately. The future carries task exceptions.
    std::optional<std::future<void>> try_submit(std::function<void()> job);

    // The owner closes and joins the pool. Work accepted before close is drained.
    void close();

private:
    void work(std::stop_token stop);

    const std::size_t queue_capacity_;
    std::mutex mutex_;
    std::condition_variable_any ready_;
    bool accepting_ = true;
    std::deque<std::packaged_task<void()>> queue_;
    std::vector<std::jthread> workers_;
};

}  // namespace pc
