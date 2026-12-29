// The core with its storage: restarts, a lost index, rolling back. The big chain is checked by replay.
#include "check.h"
#include "check_log.h"
#include "check_node.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include "CryptoNoteCore/Core.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/MinerConfig.h"

using namespace CryptoNote;

namespace {

Logging::LoggerGroup& silent = check::log();
const std::filesystem::path folder = std::filesystem::temp_directory_path() / "soldo-check-chain";

class Node {
public:
  Node() : currency(CurrencyBuilder(silent).testnet(true).currency()), node(std::make_unique<core>(currency, nullptr, silent)) {
    CoreConfig coreConfig;
    coreConfig.configFolder = folder.string();
    MinerConfig minerConfig;
    minerConfig.miningThreads = 0;
    started = node->init(coreConfig, minerConfig, true);
  }
  ~Node() {
    if (node) {
      node->deinit();
    }
  }

  // As if the power has gone off
  void crash() { node.reset(); }

  bool mine() { return check::mine(*node); }

  uint32_t height() { return node->get_current_blockchain_height(); }
  Crypto::Hash tail() { return node->get_tail_id(); }

  Currency currency;
  std::unique_ptr<core> node;
  bool started = false;
};

void clean() {
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
}

}  // namespace

TEST("the chain is the same after a restart and after the index has been lost") {
  clean();
  Crypto::Hash tail;
  uint64_t coins = 0;
  {
    Node node;
    CHECK(node.started && node.height() == 1);
    CHECK(node.mine() && node.mine() && node.mine());
    CHECK(node.height() == 4);
    tail = node.tail();
    coins = node.node->getTotalGeneratedAmount();
  }
  {
    Node node;
    CHECK(node.started && node.height() == 4 && node.tail() == tail);
  }
  std::filesystem::remove_all(folder / "index");
  Node node;
  CHECK(node.started && node.height() == 4 && node.tail() == tail);
  CHECK(node.node->getTotalGeneratedAmount() == coins);
  CHECK(node.node->get_blockchain_total_transactions() == 4);
  CHECK(node.mine() && node.height() == 5);
}

TEST("blocks are taken off and new ones take their place") {
  clean();
  Crypto::Hash second;
  Crypto::Hash last;
  {
    Node node;
    CHECK(node.mine());
    second = node.tail();
    CHECK(node.mine() && node.mine());
    CHECK(node.node->rollback(2) == 2);
    CHECK(node.tail() == second);
    CHECK(node.mine() && node.mine());
    last = node.tail();
    CHECK(node.height() == 4);
  }
  // The file holds the blocks that have been taken off, too. The index made from the file alone must pass them by.
  std::filesystem::remove_all(folder / "index");
  Node node;
  CHECK(node.started && node.height() == 4 && node.tail() == last);
  CHECK(node.node->rollback(100) == 1);
  CHECK(node.node->rollback(0) == 1 && node.node->rollback(1) == 1);
  CHECK(node.mine() && node.height() == 2);
}

TEST("a crash leaves a whole chain") {
  clean();
  {
    Node node;
    CHECK(node.mine());
    node.crash();
  }
  Node node;
  CHECK(node.started);
  CHECK(node.height() <= 2);
  CHECK(node.mine() && node.mine());
}

TEST("garbage after the blocks is not taken for blocks") {
  clean();
  Crypto::Hash tail;
  {
    Node node;
    CHECK(node.mine());
    tail = node.tail();
  }
  std::filesystem::remove_all(folder / "index");
  std::ofstream(folder / "chain.data", std::ios::binary | std::ios::app) << std::string(5000, '\x77');
  Node node;
  CHECK(node.started && node.height() == 2 && node.tail() == tail);
  CHECK(node.mine() && node.height() == 3);
}

int main() {
  const int result = check::run();
  std::error_code ignore;
  std::filesystem::remove_all(folder, ignore);
  return result;
}
