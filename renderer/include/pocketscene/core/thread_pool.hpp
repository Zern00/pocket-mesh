#pragma once
#include <condition_variable>
#include <deque>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

namespace pocketscene {
class ThreadPool {
    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::deque<std::packaged_task<void()>> tasks_;
    std::vector<std::jthread> workers_;

  public:
    explicit ThreadPool(unsigned count) {
        if (!count) {
            throw std::invalid_argument("No import workers");
        }
        for (unsigned i = 0; i < count; ++i) {
            workers_.emplace_back([this](std::stop_token stop) {
                for (;;) {
                    std::unique_lock lock(mutex_);
                    if (!ready_.wait(lock, stop, [this] { return !tasks_.empty(); }) ||
                        stop.stop_requested()) {
                        return;
                    }
                    auto task = std::move(tasks_.front());
                    tasks_.pop_front();
                    lock.unlock();
                    task();
                }
            });
        }
    }
    ~ThreadPool() {
        for (auto &w : workers_) {
            w.request_stop();
        }
    }
    template <typename F> auto Submit(F fn) {
        std::packaged_task<std::invoke_result_t<F>()> task(std::move(fn));
        auto result = task.get_future();
        {
            std::lock_guard lock(mutex_);
            tasks_.emplace_back(std::move(task));
        }
        ready_.notify_one();
        return result;
    }
};
} // namespace pocketscene
