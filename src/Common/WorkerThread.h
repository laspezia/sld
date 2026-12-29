// A thread that does what it is told, one thing after another.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace Common {

class WorkerThread {
public:
  ~WorkerThread() { stop(); }

  // What has been posted before the start is done after it.
  void start();
  // Finishes the present task and forgets the rest
  void stop();
  void post(std::function<void()> task);

private:
  void run();

  std::mutex m_mutex;
  std::condition_variable m_changed;
  std::deque<std::function<void()>> m_tasks;
  bool m_stopped = true;
  std::thread m_thread;
};

}
