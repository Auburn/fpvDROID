// fpvDROID desktop: a Worker (ports.h) with a thread of its own, which it starts at the first job.
#pragma once
#include <functional>
#include <memory>
#include <thread>

#include "ports.h"

namespace kp::desk {

class ThreadWorker final : public Worker {
public:
  // post: has what it is given done on the session's thread. Called from this one's, also after ~ThreadWorker.
  explicit ThreadWorker(std::function<void(std::function<void()>)> post);
  // Waits for nothing: jobs not begun are dropped, and a job that hangs in the adapter's driver is left to its thread.
  // So a job owns what it uses, but for what the process keeps until its end.
  ~ThreadWorker() override;
  void run(const char *what, std::function<void()> job, std::function<void()> done) override;

private:
  struct Shared;
  std::shared_ptr<Shared> _s;  // the thread's too
  std::thread _thread;
};

}  // namespace kp::desk
