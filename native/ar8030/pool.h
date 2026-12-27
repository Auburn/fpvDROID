// SPDX-License-Identifier: GPL-2.0-or-later
//
// A fixed set of threads for the 20 MHz receiver's work, instead of a new thread for each burst (MEASURED, S25 Ultra:
// a new thread and back took 180 to 210 us, and there are two a burst).
#pragma once
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace ar8030 {

// A std::future that is waited for when let go, as std::async's is: the work holds on to its receiver.
template <class T> class Job {
public:
  Job() = default;
  explicit Job(std::future<T> f) : _f(std::move(f)) {}
  Job(Job &&) = default;
  Job &operator=(Job &&o) noexcept {
    finish();
    _f = std::move(o._f);
    return *this;
  }
  ~Job() { finish(); }
  T get() { return _f.get(); }
  template <class D> std::future_status wait_for(const D &d) const { return _f.wait_for(d); }

private:
  void finish() {
    if (_f.valid()) _f.wait();
  }
  std::future<T> _f;
};

class Pool {
public:
  // The work must not wait for other work of the pool. (The threads are made by the first call and take its thread's
  // cores and priority; they are never ended.)
  template <class F> static auto run(F work) {
    using T = decltype(work());
    static Pool *pool = new Pool;
    auto task = std::make_shared<std::packaged_task<T()>>(std::move(work));
    Job<T> job(task->get_future());
    {
      std::lock_guard<std::mutex> l(pool->_m);
      pool->_queue.emplace_back([task] { (*task)(); });
    }
    pool->_cv.notify_one();
    return job;
  }

private:
  Pool() {
    const unsigned n = std::clamp(std::thread::hardware_concurrency(), 4u, 8u);
    for (unsigned i = 0; i < n; i++)
      std::thread([this] {
        for (;;) {
          std::function<void()> next;
          {
            std::unique_lock<std::mutex> l(_m);
            _cv.wait(l, [this] { return !_queue.empty(); });
            next = std::move(_queue.front());
            _queue.pop_front();
          }
          next();
        }
      }).detach();
  }
  std::mutex _m;
  std::condition_variable _cv;
  std::deque<std::function<void()>> _queue;
};

}  // namespace ar8030
