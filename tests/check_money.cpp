// Money on a chain of our own: payments, double spends, roll backs, going over to another branch.
#include "check_coins.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <sstream>
#include <thread>

#include "InProcessNode/InProcessNode.h"
#include "PaymentGate/WalletService.h"
#include "System/Dispatcher.h"
#include "System/Timer.h"
#include "Wallet/WalletGreen.h"
#include "WalletLegacy/WalletLegacy.h"

using namespace CryptoNote;
using namespace std::chrono_literals;

using namespace check;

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

  const auto blockWith = [&](const Transaction& tx) {
    difficulty_type difficulty = 0;
    Block block = node.next(alice.address, difficulty);
    block.transactionHashes = {getObjectHash(tx)};
    // The miner takes the fee, or the block would be refused for that
    block.baseTransaction.outputs.back().amount += fee;
    require(check::prove(block, difficulty), "the proof of work is found");
    return block_complete_entry{Common::asString(toBinaryArray(block)), {Common::asString(toBinaryArray(tx))}};
  };
  const auto inBlock = [&](const Transaction& tx) { return node.take(blockWith(tx)); };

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

  // The same block is good with a good payment
  Node other("wrong2");
  other.copy(node);
  CHECK(other.take(blockWith(pay(alice, coin, bob.address, fee))).m_added_to_main_chain);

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

TEST("a forged payment that is known by its height and hash stays, no other one") {
  Node node("forged");
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  const std::vector<Coin> coins = enrich(node, alice);
  const auto forge = [&](const Coin& coin) {
    Transaction tx = pay(alice, coin, bob.address, fee);
    reinterpret_cast<uint8_t*>(&tx.signatures[0][0])[5] ^= 1;
    return tx;
  };
  const Transaction known = forge(coins[0]);
  const Transaction another = forge(coins[1]);
  const uint32_t height = node.height();
  const auto block = [&](const Transaction& tx) {
    difficulty_type difficulty = 0;
    Block result = node.next(alice.address, difficulty);
    result.transactionHashes = {getObjectHash(tx)};
    result.baseTransaction.outputs.back().amount += fee;
    require(check::prove(result, difficulty), "the proof of work is found");
    return block_complete_entry{Common::asString(toBinaryArray(result)), {Common::asString(toBinaryArray(tx))}};
  };

  const std::string id = Common::podToHex(getObjectHash(known));
  Node right("forged-right", true, parameters::FORK_HEIGHT_TESTNET, {height, id.c_str()});
  Node wrong("forged-wrong", true, parameters::FORK_HEIGHT_TESTNET, {height + 1, id.c_str()});
  right.copy(node);
  wrong.copy(node);
  CHECK(isRefused(node.take(block(known))) && isRefused(wrong.take(block(known))));
  CHECK(isRefused(right.take(block(another))) && right.height() == height);
  CHECK(right.take(block(known)).m_added_to_main_chain && right.received(bob) == coins[0].amount - fee);
  // The coin has been spent for good
  CHECK(right.send(pay(alice, coins[0], alice.address, fee)).m_verification_failed);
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

TEST("before the fork a longer branch wins only if it has our payments") {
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

TEST("after the fork more work wins, whatever payments there are") {
  Node first("work-first", true, RICH_HEIGHT);
  Node second("work-second", true, RICH_HEIGHT);
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const AccountKeys carol = newAccount();
  const uint64_t fee = first.currency.minimumFee();
  const std::vector<Coin> coins = enrich(first, alice);
  second.copy(first);

  // The other branch does not know of the payment: it goes back to the pool and into a later block
  const Transaction late = pay(alice, coins[0], bob.address, fee);
  CHECK(first.send(late).m_added_to_pool);
  first.mine(alice.address);
  const auto empty1 = second.mine(carol.address);
  const auto empty2 = second.mine(carol.address);
  CHECK(!first.take(empty1).m_added_to_main_chain && first.received(bob) == coins[0].amount - fee);
  const auto over = first.take(empty2);
  CHECK(over.m_added_to_main_chain && over.m_switched_to_alt_chain && !over.m_verification_failed);
  CHECK(first.tail() == second.tail() && first.pool() == 1 && first.received(bob) == 0);
  second.take(first.mine(alice.address));
  CHECK(first.tail() == second.tail() && first.pool() == 0 && first.received(bob) == coins[0].amount - fee);

  // The same coin has been paid to different people in two branches. Both nodes come to one of them and go on
  CHECK(first.send(pay(alice, coins[1], bob.address, fee)).m_added_to_pool);
  CHECK(second.send(pay(alice, coins[1], carol.address, fee)).m_added_to_pool);
  first.mine(alice.address);
  const auto other1 = second.mine(alice.address);
  const auto other2 = second.mine(alice.address);
  CHECK(!first.take(other1).m_added_to_main_chain && first.take(other2).m_switched_to_alt_chain);
  CHECK(first.tail() == second.tail() && first.received(bob) == coins[0].amount - fee);
  CHECK(first.received(carol) == second.received(carol));
  for (int i = 0; i < 3; ++i) {
    CHECK(second.take(first.mine(bob.address)).m_added_to_main_chain);
  }
  CHECK(first.tail() == second.tail() && first.node->getTotalGeneratedAmount() == second.node->getTotalGeneratedAmount());

  // With as much work the first one stays
  const auto mine = first.mine(bob.address);
  const Crypto::Hash tail = first.tail();
  CHECK(!first.take(second.mine(bob.address)).m_added_to_main_chain && first.tail() == tail);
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

TEST("the fork brings its reward and its confirmations into the blocks") {
  constexpr uint32_t FORK = RICH_HEIGHT + 2;
  constexpr uint32_t WINDOW = static_cast<uint32_t>(parameters::MINED_MONEY_UNLOCK_WINDOW_FORK);
  Node node("fork", true, FORK);
  const AccountKeys alice = newAccount();
  const AccountKeys miner = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  enrich(node, alice);
  node.mine(alice.address, FORK - node.height());
  node.mine(miner.address);
  const Transaction& mined = node.block(FORK).baseTransaction;
  CHECK(node.block(FORK - 1).baseTransaction.unlockTime != FORK - 1 + WINDOW && mined.unlockTime == FORK + WINDOW);
  const uint64_t reward = node.received(miner);
  CHECK(reward >= parameters::COMMON_REWARD_FORK && reward % parameters::COMMON_REWARD_FORK == 0);

  // It is spent as soon as its time comes and not before
  const Coin coin = biggest(node.coins(miner, FORK, FORK + 1));
  const Transaction tx = pay(miner, coin, alice.address, fee);
  node.mine(alice.address, WINDOW - 2);
  CHECK(node.send(tx).m_verification_failed);
  node.mine(alice.address, 1);
  CHECK(node.send(tx).m_added_to_pool);
  node.mine(alice.address);
  CHECK(node.pool() == 0);

  // No branch goes deeper than the confirmations
  Node other("fork2", true, FORK);
  other.copy(node);
  const uint32_t common = node.height();
  node.mine(alice.address, WINDOW + 1);
  other.mine(miner.address, WINDOW + 3);
  const auto late = node.take(other.entry(common));
  CHECK(isRefused(late) && late.m_another_branch);
}

TEST("after the fork the miner takes exactly his due, and a ring names a coin once") {
  Node node("strict", true, RICH_HEIGHT + 2);
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const uint64_t fee = node.currency.minimumFee();
  const std::vector<Coin> coins = enrich(node, alice);
  const auto take = [&](const Transaction& tx, uint64_t taken) {
    difficulty_type difficulty = 0;
    Block block = node.next(alice.address, difficulty);
    block.transactionHashes = {getObjectHash(tx)};
    block.baseTransaction.outputs.back().amount += taken;
    require(check::prove(block, difficulty), "the proof of work is found");
    return node.take({Common::asString(toBinaryArray(block)), {Common::asString(toBinaryArray(tx))}});
  };
  const auto usual = [&](size_t number) { return pay(alice, coins[number], bob.address, fee); };
  const auto twice = [&](size_t number) { return pay(alice, coins[number], bob.address, fee, {coins[number]}); };
  CHECK(hasDuplicateRingMembers(twice(0)));

  // Before it nobody minds
  CHECK(take(usual(0), fee * 2).m_added_to_main_chain);
  CHECK(take(twice(1), fee).m_added_to_main_chain);
  // From the fork on
  CHECK(node.height() == RICH_HEIGHT + 2);
  CHECK(isRefused(take(usual(2), fee * 2)) && isRefused(take(usual(2), 0)));
  CHECK(isRefused(take(twice(3), fee)));
  CHECK(take(usual(2), fee).m_added_to_main_chain && take(usual(3), fee).m_added_to_main_chain);

  // An old block with a repeat is taken off, its payment is in the pool. The miner does not put it into a new block
  node.node->rollback(3);
  CHECK(node.height() == RICH_HEIGHT + 1 && node.pool() == 3);
  node.mine(alice.address, 2);
  CHECK(node.height() == RICH_HEIGHT + 3 && node.pool() == 1);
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
      std::filesystem::remove_all(std::filesystem::temp_directory_path() / "soldo-check-coins-restart" / "index");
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

TEST("the first block goes to the one who mines now, not to the one before") {
  // After the fork the difficulty of quick blocks grows slowly
  Node node("miner", true, 2);
  const AccountKeys alice = newAccount();
  const AccountKeys bob = newAccount();
  const auto mineFor = [&](const AccountKeys& owner) {
    const uint32_t from = node.height();
    CHECK(node.node->get_miner().start(owner.address, 1));
    CHECK(wait([&] { return node.height() > from; }));
    node.node->get_miner().stop();
    CHECK(!node.coins(owner, from, from + 1).empty());
    return node.height() - from;
  };
  CHECK(mineFor(alice) > 0 && mineFor(bob) > 0 && mineFor(alice) > 0);

  // The chain has moved while nobody mined here: the first block has to stand on the new end
  node.mine(bob.address);
  mineFor(bob);
}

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

  const uint64_t asked = 10000000;
  constexpr uint64_t SMALL = 1234;
  const uint64_t amount = alice.actualBalance() / 2 + SMALL;
  // The change ends with less than a coin may be, that goes to the miner, and the wallet has to say so
  const uint64_t fee = asked + parameters::DEFAULT_DUST_THRESHOLD - SMALL;
  WalletLegacyTransfer transfer{bob.getAddress(), static_cast<int64_t>(amount)};
  const TransactionId id = alice.sendTransaction(transfer, asked, "", 2);
  CHECK(id != WALLET_LEGACY_INVALID_TRANSACTION_ID);
  CHECK(wait([&] { return node.pool() == 1; }));
  CHECK(wait([&] { return bob.pendingBalance() == amount; }));

  const auto sent = [&] {
    WalletLegacyTransaction info;
    alice.getTransaction(id, info);
    return std::make_pair(info.totalAmount, info.fee);
  };
  CHECK(sent() == std::make_pair(-static_cast<int64_t>(amount + fee), fee));
  CHECK(alice.actualBalance() + alice.pendingBalance() == all - amount - fee);

  node.mine(bobKeys.address, UNLOCK + 1);
  const uint64_t mined = node.received(bobKeys) - amount;
  CHECK(wait([&] { return sent() == std::make_pair(-static_cast<int64_t>(amount + fee), fee); }));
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

namespace {

// The numbers of outputs it gives are too few
class Liar : public InProcessNode {
public:
  using InProcessNode::InProcessNode;
  void getTransactionOutsGlobalIndices(const Crypto::Hash& hash, std::vector<uint32_t>& indices, const Callback& callback) override {
    if (!isLying) {
      InProcessNode::getTransactionOutsGlobalIndices(hash, indices, callback);
      return;
    }
    ++lies;
    indices.clear();
    callback(std::error_code());
  }
  std::atomic<bool> isLying = true;
  std::atomic<int> lies = 0;
};

}

TEST("an address made from a key sees what came before it and what came while the wallet was closed") {
  Node node("restored");
  Ready ready(node);
  InProcessNode proxy(*node.node, ready);
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");
  System::Dispatcher dispatcher;
  const auto settle = [&](auto condition) {
    return wait([&] {
      System::Timer(dispatcher).sleep(20ms);
      return condition();
    });
  };

  const AccountKeys funder = newAccount();
  const std::vector<Coin> coins = enrich(node, funder);
  const uint64_t fee = node.currency.minimumFee();
  const uint64_t part = coins[0].amount - fee;
  const KeyPair view = generateKeyPair();
  const KeyPair spendKeys = generateKeyPair();
  const AccountPublicAddress address{spendKeys.publicKey, view.publicKey};
  // In several blocks, and the last one has nothing for us
  const auto receive = [&](size_t from, size_t to) {
    for (size_t i = from; i < to; ++i) {
      require(node.send(pay(funder, coins[i], address, fee)).m_added_to_pool, "the payment is sent");
      node.mine(funder.address);
    }
    node.mine(funder.address);
  };
  receive(0, 5);

  std::stringstream file;
  {
    WalletGreen wallet(dispatcher, node.currency, proxy);
    wallet.initializeWithViewKey(view.secretKey, "secret");
    wallet.createAddress_WG(spendKeys.secretKey);
    CHECK(settle([&] { return wallet.getActualBalance() + wallet.getPendingBalance() == 5 * part; }));
    CHECK(wallet.getTransactionCount() == 5);
    wallet.save_711WG(file, true, true);
    wallet.shutdown();
  }
  receive(5, 12);
  WalletGreen wallet(dispatcher, node.currency, proxy);
  wallet.load(file, "secret");
  CHECK(settle([&] { return wallet.getActualBalance() + wallet.getPendingBalance() == 12 * part; }));
  CHECK(wallet.getTransactionCount() == 12);
  wallet.shutdown();
  proxy.shutdown();
}

TEST("a wallet stands the answers of a lying node and gets its money from an honest one") {
  Node node("liar");
  Ready ready(node);
  Liar proxy(*node.node, ready);
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");
  const AccountKeys owner = newAccount();
  WalletLegacy wallet(node.currency, proxy);
  wallet.initWithKeys(owner, "w");
  node.mine(owner.address, 2);
  CHECK(wait([&] { return proxy.lies > 0; }));
  CHECK(wallet.actualBalance() + wallet.pendingBalance() == 0);
  proxy.isLying = false;
  node.mine(owner.address);
  CHECK(wait([&] { return wallet.actualBalance() + wallet.pendingBalance() == node.received(owner); }));
  wallet.shutdown();
  proxy.shutdown();
}

// On this trick exchanges have lost money: every payment is real, every one looks like a deposit, but all of them are one coin
TEST("payments sent to one and the same key are one payment") {
  Node node("twins");
  Ready ready(node);
  InProcessNode proxy(*node.node, ready);
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");

  System::Dispatcher dispatcher;
  const auto settle = [&](auto condition) {
    return wait([&] {
      System::Timer(dispatcher).sleep(20ms);
      return condition();
    });
  };
  const AccountKeys shop = newAccount();
  const AccountKeys thief = newAccount();
  const std::vector<Coin> coins = enrich(node, thief);
  const uint64_t amount = coins[0].amount - node.currency.minimumFee();
  WalletLegacy ordinary(node.currency, proxy);
  ordinary.initWithKeys(shop, "o");
  WalletGreen container(dispatcher, node.currency, proxy);
  container.initializeWithViewKey(shop.viewSecretKey, "c");
  const std::string address = container.createAddress_WG(shop.spendSecretKey);

  const Transaction payment = pay(thief, coins[0], shop.address, node.currency.minimumFee());
  const Transaction second = twin(payment, thief, coins[1]);
  const Transaction third = twin(payment, thief, coins[2]);
  const auto amounts = [&](const Transaction& tx) {
    const Crypto::Hash hash = getObjectHash(tx);
    int64_t inOrdinary = -1;
    for (size_t i = 0; i < ordinary.getTransactionCount(); ++i) {
      WalletLegacyTransaction info;
      if (ordinary.getTransaction(i, info) && info.hash == hash) {
        inOrdinary = info.totalAmount;
      }
    }
    int64_t inContainer = -1;
    for (size_t i = 0; i < container.getTransactionCount(); ++i) {
      if (container.getTransaction(i).hash == hash) {
        inContainer = container.getTransaction(i).totalAmount;
      }
    }
    return std::make_pair(inOrdinary, inContainer);
  };
  const auto are = [](int64_t value) { return std::make_pair(value, value); };
  const int64_t whole = static_cast<int64_t>(amount);

  // The second one waits in the pool while the first one is already in a block
  CHECK(node.send(payment).m_added_to_pool);
  node.mine(thief.address);
  CHECK(settle([&] { return amounts(payment) == are(whole); }));
  CHECK(node.send(second).m_added_to_pool);
  CHECK(settle([&] { return amounts(second) == are(0); }));
  node.mine(thief.address);
  CHECK(node.send(third).m_added_to_pool);
  node.mine(thief.address, UNLOCK);
  CHECK(settle([&] { return container.getActualBalance() == amount && ordinary.actualBalance() == amount; }));
  CHECK(container.getPendingBalance() == 0 && ordinary.pendingBalance() == 0);
  CHECK(settle([&] { return amounts(third) == are(0); }));
  CHECK(amounts(payment) == are(whole) && amounts(second) == are(0));

  // And the coin can be spent
  WalletLegacyTransfer transfer{node.currency.accountAddressAsString(thief.address), whole / 2};
  ordinary.sendTransaction(transfer, 10000000, "", 0);
  CHECK(settle([&] { return node.pool() == 1; }));

  container.shutdown();
  ordinary.shutdown();
  proxy.shutdown();
}

TEST("the service writes a new address to the disk before it tells it, and keeps the old container") {
  Node node("service");
  Ready ready(node);
  InProcessNode proxy(*node.node, ready);
  std::promise<std::error_code> started;
  proxy.init([&](std::error_code result) { started.set_value(result); });
  require(!started.get_future().get(), "the node answers wallets");

  System::Dispatcher dispatcher;
  const std::filesystem::path folder = std::filesystem::temp_directory_path() / "soldo-check-service";
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  const PaymentService::WalletConfiguration configuration{(folder / "container").string(), "secret"};
  const auto addressesIn = [&](const std::filesystem::path& path) {
    WalletGreen copy(dispatcher, node.currency, proxy);
    std::ifstream file(path, std::ios::binary);
    copy.load(file, "secret");
    std::vector<std::string> result;
    for (size_t i = 0; i < copy.getAddressCount(); ++i) {
      result.push_back(copy.getAddress(i));
    }
    copy.shutdown();
    return result;
  };

  PaymentService::generateNewWallet(node.currency, configuration, check::log(), dispatcher);
  WalletGreen wallet(dispatcher, node.currency, proxy);
  PaymentService::WalletService service(node.currency, dispatcher, proxy, wallet, configuration, check::log());
  service.init();
  std::vector<std::string> addresses(1);
  CHECK(!service.getAddresses(addresses) && addresses.size() == 1);
  std::string address;
  CHECK(!service.createAddress(address));
  addresses.push_back(address);
  const KeyPair imported = generateKeyPair();
  CHECK(!service.createAddress(Common::podToHex(imported.secretKey), false, address));
  addresses.push_back(address);
  CHECK(addressesIn(configuration.walletFile) == addresses);
  CHECK(service.createAddress("not a key", false, address) && service.createAddress(Common::podToHex(imported.secretKey), false, address));
  CHECK(addressesIn(configuration.walletFile) == addresses);

  // Another container in the place of this one: nothing is lost, and the service sees its payments
  const AccountKeys owner = newAccount();
  CHECK(!service.replaceWithNewWallet(Common::podToHex(owner.viewSecretKey)));
  CHECK(!service.createAddress(Common::podToHex(owner.spendSecretKey), true, address));
  CHECK(address == node.currency.accountAddressAsString(owner.address));
  CHECK(addressesIn(configuration.walletFile) == std::vector<std::string>{address});
  size_t kept = 0;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    if (entry.path().filename().string().find("before-reset") != std::string::npos) {
      ++kept;
      CHECK(addressesIn(entry.path()) == addresses);
    }
  }
  CHECK(kept == 1);

  // A payment has no confirmations until it is in a block
  const AccountKeys customer = newAccount();
  const std::vector<Coin> coins = enrich(node, customer);
  const Transaction payment = pay(customer, coins[0], owner.address, node.currency.minimumFee());
  CHECK(node.send(payment).m_added_to_pool);
  const auto confirmations = [&]() -> int64_t {
    System::Timer(dispatcher).sleep(20ms);
    PaymentService::TransactionRpcInfo info;
    return service.getTransaction(Common::podToHex(getObjectHash(payment)), info) ? -1 : info.confirmations;
  };
  CHECK(wait([&] { return confirmations() == 0; }));
  node.mine(customer.address);
  CHECK(wait([&] { return confirmations() == 1; }));
  node.mine(customer.address, UNLOCK);
  CHECK(wait([&] { return confirmations() == UNLOCK + 1; }));

  // The payment has gone out, so it is no failure if the file cannot be written
  std::filesystem::remove_all(folder);
  PaymentService::SendTransaction::Request request;
  request.sourceAddresses = {address};
  request.changeAddress = address;
  request.transfers = {{node.currency.accountAddressAsString(customer.address), coins[0].amount / 2}};
  request.anonymity = 0;
  request.fee = 10000000;
  std::string hash;
  CHECK(!service.sendTransaction(request, hash));
  CHECK(node.pool() == 1 && hash.size() == 64);
}

int main() { return check::run(); }
