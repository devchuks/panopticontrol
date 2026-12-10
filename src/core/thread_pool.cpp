#include "core/thread_pool.h"

#include <stdexcept>
#include <utility>

namespace pc {

ThreadPool::ThreadPool(const std::size_t workers, const std::size_t queue_capacity)
    : queue_capacity_(queue_capacity) {
    if (workers == 0 || queue_capacity == 0) {
        throw std::invalid_argument("ThreadPool needs at least one worker and one queue slot");
    }
    workers_.reserve(workers);
    for (std::size_t i = 0; i < workers; ++i) {
        workers_.emplace_back([this](std::stop_token stop) { work(stop); });
    }
}

ThreadPool::~ThreadPool() {
    close();
}

std::optional<std::future<void>> ThreadPool::try_submit(std::function<void()> job) {
    std::unique_lock lock(mutex_);
    if (!accepting_ || queue_.size() >= queue_capacity_) {
        return std::nullopt;
    }

    std::packaged_task<void()> task(std::move(job));
    auto result = task.get_future();
    queue_.push_back(std::move(task));
    lock.unlock();
    ready_.notify_one();
    return result;
}

void ThreadPool::close() {
    {
        std::lock_guard lock(mutex_);
        accepting_ = false;
    }
    ready_.notify_all();
    workers_.clear();
}

void ThreadPool::work(std::stop_token stop) {
    for (;;) {
        std::packaged_task<void()> task;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, stop, [this] { return !accepting_ || !queue_.empty(); });
            if (queue_.empty()) {
                return;
            }
            task = std::move(queue_.front());
            queue_.pop_front();
        }
        task();
    }
}

}  // namespace pc
