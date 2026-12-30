// The core with its storage: restarts, a lost index, rolling back. The big chain is checked by replay.
#include "check.h"
#include "check_log.h"
#include "check_node.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include "Common/StringTools.h"
#include "CryptoNoteCore/Core.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/MinerConfig.h"
#include "CryptoNoteCore/VerificationContext.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "Genesis/GenesisTransaction.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"

using namespace CryptoNote;

namespace {

Logging::LoggerGroup& silent = check::log();
const std::filesystem::path folder = std::filesystem::temp_directory_path() / "soldo-check-chain";

class Node {
public:
  explicit Node(const std::map<uint32_t, Crypto::Hash>& known = {}) :
      currency(CurrencyBuilder(silent).testnet(true).currency()), node(std::make_unique<core>(currency, nullptr, silent)) {
    Checkpoints checkpoints(silent);
    for (const auto& [height, hash] : known) {
      checkpoints.add_checkpoint(height, Common::podToHex(hash));
    }
    node->set_checkpoints(std::move(checkpoints));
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

TEST("a checkpoint that comes later leads the node off a wrong branch") {
  clean();
  std::map<uint32_t, Crypto::Hash> right;
  {
    Node node;
    for (uint32_t height = 1; height <= 8; ++height) {
      CHECK(check::mineInThePast(*node.node));
      right[height] = node.tail();
    }
    CHECK(node.node->makeCheckpoints().empty());
  }
  {
    Node node({{2, right[2]}, {5, right[5]}, {100, right[1]}});
    CHECK(node.started && node.height() == 9 && node.tail() == right[8]);
    CHECK(node.node->makeCheckpoints().size() == 3);
  }
  {
    Node node({{2, right[2]}, {5, right[5]}, {7, right[1]}});
    CHECK(node.started && node.height() == 6 && node.tail() == right[5]);
    CHECK(check::mineInThePast(*node.node) && node.height() == 7);
    // The next one is not what is expected there
    CHECK(!check::mineInThePast(*node.node) && node.height() == 7);
  }
  {
    Node node({{1, right[2]}});
    CHECK(node.started && node.height() == 1 && !check::mineInThePast(*node.node));
  }
}

TEST("one block before a checkpoint a node can still leave a wrong branch") {
  std::vector<BinaryArray> blocks;
  std::map<uint32_t, Crypto::Hash> right;
  clean();
  {
    Node node;
    for (uint32_t height = 1; height <= 6; ++height) {
      CHECK(check::mineInThePast(*node.node));
      right[height] = node.tail();
      Block block{};
      CHECK(node.node->getBlockByHash(node.tail(), block));
      blocks.push_back(toBinaryArray(block));
    }
  }
  clean();
  Node node({{5, right[5]}});
  while (node.height() < 5) {
    CHECK(check::mineInThePast(*node.node));
  }
  CHECK(!check::mineInThePast(*node.node) && node.height() == 5 && node.tail() != right[4]);
  for (const BinaryArray& block : blocks) {
    block_verification_context result{};
    node.node->handle_incoming_block_blob(block, result, false, false);
    CHECK(!result.m_verification_failed);
  }
  CHECK(node.height() == 7 && node.tail() == right[6]);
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

namespace {

block_complete_entry entry(const Block& block, const std::vector<Transaction>& transactions) {
  block_complete_entry result;
  result.block = Common::asString(toBinaryArray(block));
  for (const Transaction& tx : transactions) {
    result.txs.push_back(Common::asString(toBinaryArray(tx)));
  }
  return result;
}

// Well-formed, but spends what does not exist
Transaction worthless() {
  KeyInput input;
  input.amount = 1000;
  input.outputIndexes = {0};
  const Crypto::PublicKey point = generateKeyPair().publicKey;
  memcpy(&input.keyImage, &point, sizeof point);
  Transaction tx;
  tx.version = TRANSACTION_VERSION_1;
  tx.unlockTime = 0;
  tx.inputs.push_back(input);
  tx.outputs.push_back({1000, KeyOutput{generateKeyPair().publicKey}});
  tx.signatures.push_back(std::vector<Crypto::Signature>(1));
  return tx;
}

}  // namespace

TEST("a refused block does not leave its transactions in the pool") {
  clean();
  Node n;
  CHECK(n.started && n.mine() && n.mine());
  const uint32_t height = n.height();
  const Transaction tx = worthless();

  Block good{};
  difficulty_type difficulty = 0;
  CHECK(check::prepare(*n.node, good, difficulty));

  // The transaction is bad, everything else is right
  Block bad = good;
  bad.transactionHashes = {getObjectHash(tx)};
  CHECK(check::prove(bad, difficulty));
  block_verification_context result{};
  n.node->handleBlockWithTransactions(entry(bad, {tx}), result, false);
  CHECK(result.m_verification_failed && !result.m_added_to_main_chain);
  CHECK(n.node->get_pool_transactions_count() == 0);

  // A block from nowhere
  Block orphan = bad;
  orphan.previousBlockHash = getObjectHash(tx);
  result = {};
  n.node->handleBlockWithTransactions(entry(orphan, {tx}), result, false);
  CHECK(!result.m_added_to_main_chain && (result.m_marked_as_orphaned || result.m_verification_failed));
  CHECK(n.node->get_pool_transactions_count() == 0);

  // A stray transaction next to a good block
  CHECK(check::prove(good, difficulty));
  result = {};
  n.node->handleBlockWithTransactions(entry(good, {tx}), result, false);
  CHECK(result.m_verification_failed);
  CHECK(n.node->get_pool_transactions_count() == 0 && n.height() == height);

  result = {};
  n.node->handleBlockWithTransactions(entry(good, {}), result, false);
  CHECK(result.m_added_to_main_chain && n.height() == height + 1);
  result = {};
  n.node->handleBlockWithTransactions(entry(good, {tx}), result, false);
  CHECK(result.m_already_exists && n.node->get_pool_transactions_count() == 0);
}

TEST("the program for the first block makes the same as the real one, and a premine reaches its owner") {
  BinaryArray bytes;
  Transaction real;
  CHECK(Common::fromHex(std::string(GENESIS_COINBASE_TX_HEX), bytes) && fromBinaryArray(real, bytes));
  const Transaction empty = makeGenesisTransaction(std::nullopt);
  BinaryArray made = toBinaryArray(empty);
  CHECK(made.size() == bytes.size() && toBinaryArray(empty) != toBinaryArray(makeGenesisTransaction(std::nullopt)));
  // Only the key at the end is new every time
  CHECK(std::equal(bytes.begin(), bytes.end() - sizeof(Crypto::PublicKey), made.begin()));

  AccountKeys owner;
  const KeyPair spend = generateKeyPair();
  const KeyPair view = generateKeyPair();
  owner.address = {spend.publicKey, view.publicKey};
  owner.spendSecretKey = spend.secretKey;
  owner.viewSecretKey = view.secretKey;
  const Transaction rich = makeGenesisTransaction(Premine{owner.address, 5000000000000});
  std::vector<size_t> outputs;
  uint64_t money = 0;
  CHECK(lookup_acc_outs(owner, rich, getTransactionPublicKeyFromExtra(rich.extra), outputs, money) && money == 5000000000000 && outputs.size() == 1);
}

int main() {
  const int result = check::run();
  std::error_code ignore;
  std::filesystem::remove_all(folder, ignore);
  return result;
}
