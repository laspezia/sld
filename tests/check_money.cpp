// Money on a chain of our own: payments, double spends, roll backs, going over to another branch.
#include "check.h"
#include "check_log.h"
#include "check_node.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "Common/StringTools.h"
#include "CryptoNoteCore/Account.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/MinerConfig.h"
#include "CryptoNoteCore/VerificationContext.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"
#include "InProcessNode/InProcessNode.h"
#include "System/Dispatcher.h"
#include "System/Timer.h"
#include "Wallet/WalletGreen.h"
#include "WalletLegacy/WalletLegacy.h"

using namespace CryptoNote;
using namespace std::chrono_literals;

namespace {

// Stops the case: the rest makes no sense
void require(bool ok, const char* what) {
  if (!ok) {
    throw std::runtime_error(what);
  }
}

constexpr uint32_t UNLOCK = static_cast<uint32_t>(parameters::CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW);

AccountKeys newAccount() {
  AccountKeys keys;
  const KeyPair spend = generateKeyPair();
  const KeyPair view = generateKeyPair();
  keys.address = {spend.publicKey, view.publicKey};
  keys.spendSecretKey = spend.secretKey;
  keys.viewSecretKey = view.secretKey;
  return keys;
}

struct Coin {
  uint64_t amount;
  uint32_t globalIndex;
  Crypto::PublicKey key;
  Crypto::PublicKey transactionKey;
  size_t indexInTransaction;
};

class Node {
public:
  explicit Node(const std::string& name, bool fresh = true) :
      folder(std::filesystem::temp_directory_path() / ("soldo-check-money-" + name)),
      currency(CurrencyBuilder(check::log()).testnet(true).currency()),
      node(std::make_unique<core>(currency, nullptr, check::log())) {
    if (fresh) {
      std::filesystem::remove_all(folder);
      std::filesystem::create_directories(folder);
    }
    CoreConfig coreConfig;
    coreConfig.configFolder = folder.string();
    coreConfig.checkThreads = 2;
    MinerConfig minerConfig;
    minerConfig.miningThreads = 0;
    require(node->init(coreConfig, minerConfig, true), "the core has started");
  }
  ~Node() { node->deinit(); }

  uint32_t height() { return node->get_current_blockchain_height(); }
  Crypto::Hash tail() { return node->get_tail_id(); }
  size_t pool() { return node->get_pool_transactions_count(); }
  Block block(uint32_t height) {
    Block result;
    require(node->getBlockByHash(node->getBlockIdByHeight(height), result), "the block is known");
    return result;
  }

  // The next block with everything the pool has. Its time is counted from the previous one, with a reserve, so the difficulty falls to nothing.
  Block next(const AccountPublicAddress& to, difficulty_type& difficulty) {
    Block result{};
    uint32_t number = 0;
    require(node->get_block_template(result, to, difficulty, number, {}), "there is a template");
    // Wallets do not look at what is older than the coin itself
    result.timestamp = std::max<uint64_t>(block(height() - 1).timestamp, FIRST_BLOCK_TIMESTAMP_Z + 1000000) + 10 * parameters::DIFFICULTY_TARGET;
    return result;
  }

  block_complete_entry entry(const Block& source) {
    block_complete_entry result;
    result.block = Common::asString(toBinaryArray(source));
    std::list<Transaction> transactions;
    std::list<Crypto::Hash> missed;
    node->getTransactions(source.transactionHashes, transactions, missed, true);
    require(missed.empty(), "the transactions of the block are known");
    for (const Transaction& tx : transactions) {
      result.txs.push_back(Common::asString(toBinaryArray(tx)));
    }
    return result;
  }
  block_complete_entry entry(uint32_t height) { return entry(block(height)); }

  block_verification_context take(const block_complete_entry& entry) {
    block_verification_context result{};
    node->handleBlockWithTransactions(entry, result, false);
    return result;
  }

  // Returns what the other nodes would get
  block_complete_entry mine(const AccountPublicAddress& to) {
    difficulty_type difficulty = 0;
    Block fresh = next(to, difficulty);
    require(check::prove(fresh, difficulty), "the proof of work is found");
    const block_complete_entry result = entry(fresh);
    require(take(result).m_added_to_main_chain, "a mined block is accepted");
    return result;
  }
  void mine(const AccountPublicAddress& to, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
      mine(to);
    }
  }

  void copy(Node& from) {
    std::vector<block_complete_entry> entries;
    for (uint32_t i = height(); i < from.height(); ++i) {
      entries.push_back(from.entry(i));
    }
    node->prepareBlocks(entries);
    for (const auto& entry : entries) {
      require(take(entry).m_added_to_main_chain, "a block of the other node is accepted");
    }
  }

  tx_verification_context send(const Transaction& tx) {
    tx_verification_context result{};
    node->handle_incoming_tx(toBinaryArray(tx), result, false);
    return result;
  }

  std::vector<Coin> coins(const AccountKeys& owner, uint32_t from, uint32_t to) {
    std::vector<Coin> result;
    for (uint32_t i = from; i < to; ++i) {
      const Block source = block(i);
      std::list<Transaction> transactions;
      std::list<Crypto::Hash> missed;
      node->getTransactions(source.transactionHashes, transactions, missed);
      transactions.push_front(source.baseTransaction);
      for (const Transaction& tx : transactions) {
        std::vector<size_t> own;
        uint64_t money = 0;
        const Crypto::PublicKey transactionKey = getTransactionPublicKeyFromExtra(tx.extra);
        require(lookup_acc_outs(owner, tx, transactionKey, own, money), "the outputs are looked through");
        std::vector<uint32_t> indexes;
        require(own.empty() || node->get_tx_outputs_gindexs(getObjectHash(tx), indexes), "the outputs have their numbers");
        for (const size_t output : own) {
          result.push_back({tx.outputs[output].amount, indexes[output], std::get<KeyOutput>(tx.outputs[output].target).key, transactionKey, output});
        }
      }
    }
    return result;
  }
  uint64_t received(const AccountKeys& owner) { return received(owner, 0, height()); }
  uint64_t received(const AccountKeys& owner, uint32_t from, uint32_t to) {
    uint64_t sum = 0;
    for (const Coin& coin : coins(owner, from, to)) {
      sum += coin.amount;
    }
    return sum;
  }

  const std::filesystem::path folder;
  Currency currency;
  std::unique_ptr<core> node;
};

// The ring takes in the other coins given, they have to be of the same amount.
Transaction spend(const AccountKeys& owner, const Coin& coin, const std::vector<TransactionDestinationEntry>& to, const std::vector<Coin>& others = {}) {
  std::vector<Coin> ring = others;
  ring.push_back(coin);
  std::sort(ring.begin(), ring.end(), [](const Coin& a, const Coin& b) { return a.globalIndex < b.globalIndex; });
  TransactionSourceEntry source;
  source.amount = coin.amount;
  source.realTransactionPublicKey = coin.transactionKey;
  source.realOutputIndexInTransaction = coin.indexInTransaction;
  for (const Coin& member : ring) {
    if (member.globalIndex == coin.globalIndex) {
      source.realOutput = source.outputs.size();
    }
    source.outputs.push_back({member.globalIndex, member.key});
  }
  Transaction tx;
  require(constructTransaction(owner, {source}, to, {}, tx, 0, check::log()), "the transaction is made");
  return tx;
}

// The whole coin without the fee
Transaction pay(const AccountKeys& owner, const Coin& coin, const AccountPublicAddress& to, uint64_t fee, const std::vector<Coin>& others = {}) {
  return spend(owner, coin, {{coin.amount - fee, to}}, others);
}

Coin biggest(const std::vector<Coin>& coins) {
  require(!coins.empty(), "there is a coin");
  return *std::max_element(coins.begin(), coins.end(), [](const Coin& a, const Coin& b) { return a.amount < b.amount; });
}

bool isRefused(const block_verification_context& result) { return result.m_verification_failed && !result.m_added_to_main_chain; }

constexpr size_t PARTS = 20;
constexpr uint32_t RICH_HEIGHT = UNLOCK + 4;

// The rewards of the first thousand blocks are locked for months, only the very first one is not. It is changed for equal coins.
std::vector<Coin> enrich(Node& node, const AccountKeys& owner) {
  node.mine(owner.address, 2);
  const Coin first = biggest(node.coins(owner, 1, 2));
  // A round sum: what is smaller than a million goes to the miner as dust, and what is left here goes to him too
  const std::vector<TransactionDestinationEntry> parts(PARTS, {first.amount / PARTS / 1000000000 * 1000000000 - 1000000000, owner.address});
  require(node.send(spend(owner, first, parts)).m_added_to_pool, "the first coin is changed");
  node.mine(newAccount().address, UNLOCK + 1);
  require(node.height() == RICH_HEIGHT, "the height is as expected");
  std::vector<Coin> coins = node.coins(owner, 3, 4);
  require(coins.size() == PARTS, "all the parts are here");
  return coins;
}

}  // namespace

TEST("a payment reaches its owner, and a coin is spent only once") {
  Node node("pay");
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  const Coin coin = enrich(node, alice)[0];
  const Transaction tx = pay(alice, coin, bob.address, fee);
  CHECK(node.send(tx).m_added_to_pool && node.pool() == 1);

  // The same coin once more
  const Transaction again = pay(alice, coin, alice.address, fee * 2);
  CHECK(node.send(again).m_verification_failed && node.pool() == 1);

  node.mine(alice.address);
  CHECK(node.pool() == 0);
  CHECK(node.received(bob) == coin.amount - fee);
  CHECK(node.send(again).m_verification_failed && node.pool() == 0);

  // In a block, past the pool
  difficulty_type difficulty = 0;
  Block thief = node.next(alice.address, difficulty);
  thief.transactionHashes = {getObjectHash(again)};
  CHECK(check::prove(thief, difficulty));
  const block_complete_entry entry{Common::asString(toBinaryArray(thief)), {Common::asString(toBinaryArray(again))}};
  const uint32_t height = node.height();
  CHECK(isRefused(node.take(entry)) && node.height() == height && node.pool() == 0);
  node.mine(alice.address);
}

TEST("coins that are not ripe, forged signatures and invented money are refused") {
  Node node("wrong");
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  const std::vector<Coin> coins = enrich(node, alice);
  node.mine(alice.address);

  const auto inBlock = [&](const Transaction& tx) {
    difficulty_type difficulty = 0;
    Block block = node.next(alice.address, difficulty);
    block.transactionHashes = {getObjectHash(tx)};
    require(check::prove(block, difficulty), "the proof of work is found");
    return node.take({Common::asString(toBinaryArray(block)), {Common::asString(toBinaryArray(tx))}});
  };

  const Transaction green = pay(alice, biggest(node.coins(alice, node.height() - 1, node.height())), bob.address, fee);
  CHECK(node.send(green).m_verification_failed);
  CHECK(isRefused(inBlock(green)));

  const Coin coin = coins[0];
  Transaction forged = pay(alice, coin, bob.address, fee);
  reinterpret_cast<uint8_t*>(&forged.signatures[0][0])[5] ^= 1;
  CHECK(node.send(forged).m_verification_failed);
  CHECK(isRefused(inBlock(forged)));

  // Changed after it had been signed
  Transaction changed = pay(alice, coin, bob.address, fee);
  std::get<KeyOutput>(changed.outputs[0].target).key = generateKeyPair().publicKey;
  CHECK(node.send(changed).m_verification_failed);
  CHECK(isRefused(inBlock(changed)));

  // More goes out than comes in
  Transaction greedy = pay(alice, coin, bob.address, fee);
  greedy.outputs[0].amount += fee * 2;
  CHECK(node.send(greedy).m_verification_failed);
  CHECK(isRefused(inBlock(greedy)));

  difficulty_type difficulty = 0;
  Block generous = node.next(alice.address, difficulty);
  generous.baseTransaction.outputs.back().amount += 1;
  CHECK(check::prove(generous, difficulty));
  CHECK(isRefused(node.take({Common::asString(toBinaryArray(generous)), {}})));

  Block lazy = node.next(alice.address, difficulty);
  CHECK(!node.take({Common::asString(toBinaryArray(lazy)), {}}).m_added_to_main_chain);
  CHECK(node.pool() == 0);
  CHECK(node.send(pay(alice, coin, bob.address, fee)).m_added_to_pool);
}

TEST("a ring hides the coin and is checked as a whole") {
  Node node("ring");
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  const std::vector<Coin> coins = enrich(node, alice);
  const Coin coin = coins[7];
  std::vector<Coin> others = coins;
  others.erase(others.begin() + 7);
  const Transaction tx = pay(alice, coin, bob.address, fee, others);
  CHECK(std::get<KeyInput>(tx.inputs[0]).outputIndexes.size() == others.size() + 1);

  Transaction forged = tx;
  reinterpret_cast<uint8_t*>(&forged.signatures[0].back())[40] ^= 1;
  CHECK(node.send(forged).m_verification_failed);
  CHECK(node.send(tx).m_added_to_pool);
  node.mine(alice.address);
  CHECK(node.received(bob) == coin.amount - fee);

  // The image of the coin gives it away whoever stands around
  CHECK(node.send(pay(alice, coin, bob.address, fee)).m_verification_failed);
}

TEST("a payment taken off with its block waits in the pool and comes back") {
  Node node("back");
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  const Coin coin = enrich(node, alice)[0];
  const Transaction tx = pay(alice, coin, bob.address, fee);
  CHECK(node.send(tx).m_added_to_pool);
  node.mine(alice.address);
  node.mine(alice.address);
  const uint32_t height = node.height();

  node.node->rollback(2);
  CHECK(node.height() == height - 2 && node.pool() == 1);
  CHECK(node.received(bob) == 0);
  CHECK(node.send(pay(alice, coin, alice.address, fee * 2)).m_verification_failed);
  node.mine(alice.address);
  node.mine(alice.address);
  CHECK(node.pool() == 0 && node.received(bob) == coin.amount - fee);
}

TEST("a longer branch wins if it has our payments") {
  Node first("first");
  Node second("second");
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = first.currency.minimumFee();
  const Coin coin = enrich(first, alice)[0];
  second.copy(first);
  CHECK(second.tail() == first.tail());
  const uint32_t common = first.height();

  const Transaction tx = pay(alice, coin, bob.address, fee);
  CHECK(first.send(tx).m_added_to_pool);
  first.mine(alice.address);
  CHECK(first.received(bob) == coin.amount - fee);

  // Without the payment: the rules do not let us go there, and it is not the fault of the one who sent it
  const auto empty1 = second.mine(bob.address);
  const auto empty2 = second.mine(bob.address);
  const Crypto::Hash tail = first.tail();
  const auto one = first.take(empty1);
  CHECK(!one.m_verification_failed && !one.m_added_to_main_chain);
  const auto two = first.take(empty2);
  CHECK(isRefused(two) && two.m_another_branch);
  CHECK(first.tail() == tail && first.pool() == 0);

  // With the payment
  second.node->rollback(2);
  CHECK(second.height() == common && second.send(tx).m_added_to_pool);
  const auto full1 = second.mine(alice.address);
  const auto full2 = second.mine(alice.address);
  CHECK(!first.take(full1).m_added_to_main_chain && first.tail() == tail);
  const auto last = first.take(full2);
  CHECK(last.m_added_to_main_chain && last.m_switched_to_alt_chain);
  CHECK(first.tail() == second.tail() && first.height() == common + 2);
  CHECK(first.pool() == 0 && first.received(bob) == coin.amount - fee);
  CHECK(first.node->getTotalGeneratedAmount() == second.node->getTotalGeneratedAmount());
  first.mine(bob.address);
}

TEST("a branch that has parted long ago is refused without blame") {
  Node first("near");
  Node second("far");
  const AccountPublicAddress address = newAccount().address;
  first.mine(address, 3);
  second.copy(first);
  first.mine(address, UNLOCK + 3);
  second.mine(address, UNLOCK + 5);
  const auto result = first.take(second.entry(4));
  CHECK(isRefused(result) && result.m_another_branch);
}

TEST("the money is the same after a restart and for a node that starts from nothing") {
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  std::vector<Coin> coins;
  uint64_t received = 0;
  uint64_t generated = 0;
  Crypto::Hash tail;
  {
    Node node("restart");
    const uint64_t fee = node.currency.minimumFee();
    coins = enrich(node, alice);
    for (size_t i = 0; i < 6; ++i) {
      CHECK(node.send(pay(alice, coins[i], bob.address, fee)).m_added_to_pool);
      if (i % 2 == 1) {
        node.mine(alice.address);
      }
    }
    received = node.received(bob);
    generated = node.node->getTotalGeneratedAmount();
    tail = node.tail();
    Node beginner("beginner");
    beginner.copy(node);
    CHECK(beginner.tail() == tail && beginner.received(bob) == received && beginner.node->getTotalGeneratedAmount() == generated);
  }
  CHECK(received > 0);
  for (const bool lost : {false, true}) {
    if (lost) {
      std::filesystem::remove_all(std::filesystem::temp_directory_path() / "soldo-check-money-restart" / "index");
    }
    Node node("restart", false);
    CHECK(node.tail() == tail && node.received(bob) == received && node.node->getTotalGeneratedAmount() == generated);
    CHECK(node.node->get_blockchain_total_transactions() == node.height() + 1 + 6);
    // The node remembers which coins have been spent
    CHECK(node.send(pay(alice, coins[5], bob.address, node.currency.minimumFee())).m_verification_failed);
    CHECK(node.send(pay(alice, coins[lost ? 7 : 6], bob.address, node.currency.minimumFee())).m_added_to_pool);
  }
}

namespace {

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

}  // namespace

TEST("wallets send and receive") {
  Node node("wallets");
  Ready ready(node);
  InProcessNode proxy(*node.node, ready);
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");

  const AccountKeys aliceKeys = newAccount();
  const AccountKeys bobKeys = newAccount();
  WalletLegacy alice(node.currency, proxy);
  WalletLegacy bob(node.currency, proxy);
  alice.initWithKeys(aliceKeys, "a");
  bob.initWithKeys(bobKeys, "b");

  const Coin part = enrich(node, aliceKeys)[0];
  const uint64_t all = part.amount * PARTS + node.received(aliceKeys, 2, 3);
  CHECK(wait([&] { return alice.actualBalance() + alice.pendingBalance() == all && alice.actualBalance() == part.amount * PARTS; }));

  const uint64_t fee = 10000000;
  const uint64_t amount = alice.actualBalance() / 2;
  WalletLegacyTransfer transfer{bob.getAddress(), static_cast<int64_t>(amount)};
  const TransactionId id = alice.sendTransaction(transfer, fee, "", 2);
  CHECK(id != WALLET_LEGACY_INVALID_TRANSACTION_ID);
  CHECK(wait([&] { return node.pool() == 1; }));
  CHECK(wait([&] { return bob.pendingBalance() == amount; }));

  node.mine(bobKeys.address, UNLOCK + 1);
  const uint64_t mined = node.received(bobKeys) - amount;
  CHECK(wait([&] { return bob.actualBalance() + bob.pendingBalance() == amount + mined; }));
  CHECK(wait([&] { return alice.actualBalance() + alice.pendingBalance() == all - amount - fee; }));

  // And back, everything there is
  CHECK(wait([&] { return bob.actualBalance() >= amount; }));
  const uint64_t back = bob.actualBalance() - fee;
  bob.sendTransaction(WalletLegacyTransfer{alice.getAddress(), static_cast<int64_t>(back)}, fee, "", 0);
  CHECK(wait([&] { return node.pool() == 1; }));
  node.mine(bobKeys.address, 1);
  CHECK(wait([&] { return alice.actualBalance() + alice.pendingBalance() == all - amount - fee + back; }));

  alice.shutdown();
  bob.shutdown();
  proxy.shutdown();
}

TEST("a wallet with many addresses keeps them apart and is read back") {
  Node node("many");
  Ready ready(node);
  InProcessNode proxy(*node.node, ready);
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");

  System::Dispatcher dispatcher;
  const auto settle = [&](auto condition) {
    return wait([&] {
      System::Timer(dispatcher).sleep(20ms);  // the wallet lives in this thread
      return condition();
    });
  };
  const auto address = [&](const std::string& text) {
    AccountPublicAddress result;
    require(node.currency.parseAccountAddressString(text, result), "the address is right");
    return result;
  };

  const AccountKeys funder = newAccount();
  const std::string stranger = node.currency.accountAddressAsString(newAccount().address);
  const std::vector<Coin> coins = enrich(node, funder);
  const uint64_t part = coins[0].amount;
  const uint64_t fee = 10000000;
  const uint64_t amount = part / 2;
  std::stringstream file;
  std::string first;
  std::string second;
  {
    WalletGreen wallet(dispatcher, node.currency, proxy);
    wallet.initialize("secret");
    // With given keys the wallet looks through the whole chain
    first = wallet.createAddress_WG(generateKeyPair().secretKey);
    second = wallet.createAddress_WG(generateKeyPair().secretKey);
    CHECK(wallet.getAddressCount() == 2 && wallet.getAddress(0) == first && wallet.getAddress(1) == second);
    CHECK(node.send(pay(funder, coins[0], address(first), 0 + node.currency.minimumFee())).m_added_to_pool);
    CHECK(node.send(spend(funder, coins[1], {{part - fee, address(second)}})).m_added_to_pool);
    CHECK(settle([&] { return wallet.getPendingBalance(second) == part - fee; }));
    node.mine(funder.address, UNLOCK + 1);
    CHECK(settle([&] { return wallet.getActualBalance() == 2 * part - fee - node.currency.minimumFee(); }));
    CHECK(wallet.getActualBalance(first) == part - node.currency.minimumFee() && wallet.getActualBalance(second) == part - fee);

    TransactionParameters parameters;
    parameters.sourceAddresses = {second};
    parameters.changeDestination = second;
    parameters.destinations = {{stranger, amount}};
    parameters.fee = fee;
    const size_t id = wallet.transfer(parameters);
    CHECK(node.pool() == 1 && wallet.getTransaction(id).state == WalletTransactionState::SUCCEEDED);
    node.mine(funder.address);
    CHECK(settle([&] { return wallet.getActualBalance(second) + wallet.getPendingBalance(second) == part - amount - 2 * fee && wallet.getTransaction(id).blockHeight + 1 == node.height(); }));
    CHECK(wallet.getActualBalance(first) == part - node.currency.minimumFee());
    CHECK(wallet.getTransactionCount() == 3);

    // The payment is taken off with its block and comes back
    node.node->rollback(1);
    CHECK(node.pool() == 1);
    node.mine(funder.address, 2);
    CHECK(settle([&] { return wallet.getTransaction(id).blockHeight + 2 == node.height(); }));
    wallet.save_711WG(file, true, true);
    wallet.shutdown();
  }
  {
    WalletGreen wallet(dispatcher, node.currency, proxy);
    CHECK(check::throws([&] { std::stringstream copy(file.str()); WalletGreen(dispatcher, node.currency, proxy).load(copy, "wrong"); }));
    wallet.load(file, "secret");
    CHECK(wallet.getAddressCount() == 2 && wallet.getAddress(0) == first && wallet.getAddress(1) == second);
    CHECK(settle([&] { return wallet.getActualBalance(second) + wallet.getPendingBalance(second) == part - amount - 2 * fee; }));
    CHECK(wallet.getActualBalance(first) == part - node.currency.minimumFee() && wallet.getTransactionCount() == 3);
    wallet.deleteAddress(second);
    CHECK(wallet.getAddressCount() == 1 && wallet.getActualBalance() == part - node.currency.minimumFee());
    wallet.shutdown();
  }
  proxy.shutdown();
}

int main() { return check::run(); }
