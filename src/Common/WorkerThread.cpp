#include "WorkerThread.h"

namespace Common {

void WorkerThread::start() {
  stop();
  m_stopped = false;
  m_thread = std::thread([this] { run(); });
}

void WorkerThread::stop() {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stopped = true;
  }
  m_changed.notify_all();
  if (m_thread.joinable()) {
    m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_tasks.clear();
  }
}

void WorkerThread::post(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_tasks.push_back(std::move(task));
  }
  m_changed.notify_one();
}

void WorkerThread::run() {
  std::unique_lock<std::mutex> lock(m_mutex);
  for (;;) {
    m_changed.wait(lock, [this] { return m_stopped || !m_tasks.empty(); });
    if (m_stopped) {
      return;
    }
    const std::function<void()> task = std::move(m_tasks.front());
    m_tasks.pop_front();
    lock.unlock();
    task();
    lock.lock();
  }
}

}
