#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace roommate::manager {

// One thread per server, so a server's commands run one after another (an SSH session is not
// shared between threads) while servers work side by side.
class Worker {
public:
  Worker() : thread_([this] { loop(); }) {}
  ~Worker() {
    {
      std::lock_guard l(m_);
      stop_ = true;
    }
    cv_.notify_one();
    thread_.join();
  }
  void post(std::function<void()> job) {
    {
      std::lock_guard l(m_);
      jobs_.push_back(std::move(job));
    }
    cv_.notify_one();
  }

private:
  void loop() {
    for (;;) {
      std::function<void()> job;
      {
        std::unique_lock l(m_);
        cv_.wait(l, [this] { return stop_ || !jobs_.empty(); });
        if (jobs_.empty()) {
          return;
        }
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      job();
    }
  }
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> jobs_;
  bool stop_ = false;
  std::thread thread_;
};

// The workers by name, each made at its first job.
class Workers {
public:
  ~Workers() { finish(); }
  void post(const std::string& name, std::function<void()> job) {
    std::lock_guard l(m_);
    auto& worker = by_name_[name];
    if (!worker) {
      worker = std::make_unique<Worker>();
    }
    worker->post(std::move(job));
  }
  // Waits for all jobs. They may post more meanwhile, so the lock is not held.
  void finish() {
    std::map<std::string, std::unique_ptr<Worker>> all;
    {
      std::lock_guard l(m_);
      all.swap(by_name_);
    }
  }

private:
  std::mutex m_;
  std::map<std::string, std::unique_ptr<Worker>> by_name_;
};

}
