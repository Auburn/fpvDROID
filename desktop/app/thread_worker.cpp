// fpvDROID desktop: a Worker with a thread of its own. See thread_worker.h.
#include "thread_worker.h"

#include <condition_variable>
#include <cstdio>
#include <deque>
#include <exception>
#include <mutex>
#include <utility>

namespace kp::desk {

struct ThreadWorker::Shared {
  struct Job {
    const char *what;
    std::function<void()> job, done;
  };
  explicit Shared(std::function<void(std::function<void()>)> p) : post(std::move(p)) {}
  const std::function<void(std::function<void()>)> post;
  std::mutex m;
  std::condition_variable cv;
  std::deque<Job> jobs;
  bool busy = false, ended = false;

  void work() {
    std::unique_lock l(m);
    for (;;) {
      cv.wait(l, [&] { return ended || !jobs.empty(); });
      if (ended) return;
      Job j = std::move(jobs.front());
      jobs.pop_front();
      busy = true;
      l.unlock();
      try {
        j.job();
      } catch (const std::exception &e) {  // (a file system's, say: no reason to take the live picture down)
        std::fprintf(stderr, "%s: %s\n", j.what, e.what());
      }
      j.job = nullptr;  // (what it held goes before the word that it is over)
      if (j.done) post(std::move(j.done));
      j = {};
      l.lock();
      busy = false;
    }
  }
};

ThreadWorker::ThreadWorker(std::function<void(std::function<void()>)> post)
    : _s(std::make_shared<Shared>(std::move(post))) {}

ThreadWorker::~ThreadWorker() {
  if (!_thread.joinable()) return;
  bool busy;
  {
    const std::lock_guard l(_s->m);
    _s->ended = true;
    busy = _s->busy;
  }
  _s->cv.notify_all();
  busy ? _thread.detach() : _thread.join();
}

void ThreadWorker::run(const char *what, std::function<void()> job, std::function<void()> done) {
  {
    const std::lock_guard l(_s->m);
    _s->jobs.push_back({what, std::move(job), std::move(done)});
  }
  if (!_thread.joinable()) _thread = std::thread([s = _s] { s->work(); });
  _s->cv.notify_all();
}

}  // namespace kp::desk
