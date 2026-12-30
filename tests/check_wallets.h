// What the checks of wallets have in common: a node that answers them and waiting for what comes from another thread.
#pragma once

#include "check_coins.h"

#include <chrono>
#include <future>
#include <thread>

#include "InProcessNode/InProcessNode.h"
#include "System/Dispatcher.h"
#include "System/Timer.h"

namespace check {

using namespace std::chrono_literals;

// The node is always ready
class Ready : public ICryptoNoteProtocolQuery {
public:
  explicit Ready(Node& node) : m_node(node) {}
  bool addObserver(ICryptoNoteProtocolObserver*) override { return true; }
  bool removeObserver(ICryptoNoteProtocolObserver*) override { return true; }
  uint32_t getObservedHeight() const override { return m_node.height(); }
  size_t getPeerCount() const override { return 1; }
  bool isSynchronized() const override { return true; }

private:
  Node& m_node;
};

template <typename Condition>
bool wait(Condition condition, std::chrono::seconds limit = 20s) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(20ms);
  }
  return false;
}

// The same for wallets that live in this thread
template <typename Condition>
bool settle(System::Dispatcher& dispatcher, Condition condition, std::chrono::seconds limit = 20s) {
  return wait([&] {
    System::Timer(dispatcher).sleep(5ms);
    return condition();
  }, limit);
}

inline void start(InProcessNode& proxy) {
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");
}

}  // namespace check
