#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace venture::launcher {
// Single-owner tasks return completions that are applied only by the UI thread.
class Worker {
public:
  using Completion = std::function<void()>;
  using Task = std::function<Completion(std::stop_token)>;
  // Jobs run in order unless the owner opts into parallel, independent work.
  explicit Worker(std::function<void()> wake, size_t concurrency = 1) : wake_(std::move(wake)) {
    for (size_t i = 0; i < concurrency; ++i)
      threads_.emplace_back([this](std::stop_token stop) { run(stop); });
  }
  ~Worker() { stop(); }
  void stop() {
    for (auto &thread : threads_)
      thread.request_stop();
    cv_.notify_all();
    threads_.clear(); // jthread joins on destruction
  }
  void submit(Task task) {
    {
      std::lock_guard lock(mutex_);
      tasks_.push_back(std::move(task));
    }
    cv_.notify_one();
  }
  void drain() {
    std::deque<Completion> results;
    {
      std::lock_guard lock(mutex_);
      results.swap(results_);
    }
    for (auto &result : results)
      result();
  }

private:
  void run(std::stop_token stop) {
    while (!stop.stop_requested()) {
      Task task;
      {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, stop, [&] { return !tasks_.empty(); });
        if (stop.stop_requested())
          return;
        task = std::move(tasks_.front());
        tasks_.pop_front();
      }
      if (auto result = task(stop)) {
        std::lock_guard lock(mutex_);
        results_.push_back(std::move(result));
      }
      wake_();
    }
  }
  std::mutex mutex_;
  std::condition_variable_any cv_;
  std::deque<Task> tasks_;
  std::deque<Completion> results_;
  std::function<void()> wake_;
  std::vector<std::jthread> threads_;
};
} // namespace venture::launcher
