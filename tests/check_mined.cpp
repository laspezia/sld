// Blocks with a real proof of work and something wrong inside. Their maker has paid for them with his work, so nothing stops them before the
// deepest checks. A node may refuse such a block, but it must stay as it was: with the same chain, the same index, and ready for the next block.
#include "check_coins.h"

#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <unordered_set>

#include "CryptoNoteCore/KeyValueStore.h"
#include "CryptoNoteCore/TransactionExtra.h"

using namespace CryptoNote;
using namespace check;

namespace {

constexpr uint32_t FAR = 100000;

// A long pass is started by hand: check_mined <rounds> <seed>
size_t rounds = 200;
unsigned seed = 1;

block_complete_entry pack(const Block& block, const std::vector<Transaction>& payments) {
  block_complete_entry entry;
  entry.block = Common::asString(toBinaryArray(block));
  for (const Transaction& tx : payments) {
    entry.txs.push_back(Common::asString(toBinaryArray(tx)));
  }
  return entry;
}

void name(Block& block, const std::vector<Transaction>& payments) {
  block.transactionHashes.clear();
  for (const Transaction& tx : payments) {
    block.transactionHashes.push_back(getObjectHash(tx));
  }
}

// Everything the index on the disk has. Where the blocks lie in the file depends on what was there before, that is not compared
std::map<std::string, std::string> indexOf(const std::filesystem::path& folder) {
  std::map<std::string, std::string> all;
  KeyValueStore(folder / "index").visit("", std::string(1, '\xFF'), [&](std::string_view key, std::string_view value) {
    std::string kept(value);
    if (key.starts_with('B')) {
      kept.erase(sizeof(Crypto::Hash), sizeof(uint64_t));
    } else if (key.starts_with('V')) {
      kept.resize(2 * sizeof(uint32_t) + sizeof(uint64_t));
    }
    all.emplace(key, kept);
    return true;
  });
  return all;
}

// The same chain given to a node that has never seen anything wrong
void compareWithNew(std::unique_ptr<Node>& node, const std::string& name) {
  const std::filesystem::path folder = node->folder;
  std::filesystem::path other;
  {
    Node fresh(name, true, node->currency.forkHeight());
    fresh.copy(*node);
    CHECK(fresh.tail() == node->tail());
    other = fresh.folder;
  }
  node.reset();
  const auto here = indexOf(folder);
  const auto there = indexOf(other);
  CHECK(!here.empty() && here == there);
}

// A payment with the whole coin, nothing is left for the miner: the block needs no change then
Transaction payAll(const AccountKeys& owner, const Coin& coin, const AccountPublicAddress& to) {
  return spend(owner, coin, {{coin.amount, to}});
}

Coin madeBy(const Transaction& tx, const AccountKeys& owner, uint32_t globalIndex) {
  const Crypto::PublicKey key = getTransactionPublicKeyFromExtra(tx.extra);
  std::vector<size_t> own;
  uint64_t money = 0;
  require(lookup_acc_outs(owner, tx, key, own, money) && own.size() == 1, "the payment has one output for the owner");
  return {tx.outputs[own[0]].amount, globalIndex, std::get<KeyOutput>(tx.outputs[own[0]].target).key, key, own[0]};
}

// Any outputs at all, signed as they should be
Transaction sign(Transaction tx, const AccountKeys& owner, const Coin& coin) {
  KeyPair ephemeral;
  KeyInput input;
  input.amount = coin.amount;
  input.outputIndexes = {coin.globalIndex};
  require(generate_key_image_helper(owner, coin.transactionKey, coin.indexInTransaction, ephemeral, input.keyImage), "the coin has its image");
  tx.inputs = {input};
  tx.signatures.assign(1, std::vector<Crypto::Signature>(1));
  Crypto::generate_ring_signature(getObjectHash(static_cast<const TransactionPrefix&>(tx)), input.keyImage, {&coin.key}, ephemeral.secretKey, 0,
    tx.signatures[0].data());
  return tx;
}

// An output that is opened by an ordinary signature. Nobody makes such ones, but the rules know them
Transaction toShared(const AccountKeys& owner, const Coin& coin, uint64_t amount, const Crypto::PublicKey& key) {
  Transaction tx;
  tx.version = TRANSACTION_VERSION_2;
  tx.unlockTime = 0;
  tx.outputs = {{amount, MultisignatureOutput{{key}, 1, 0}}};
  addTransactionPublicKeyToExtra(tx.extra, generateKeyPair().publicKey);
  return sign(tx, owner, coin);
}

Transaction fromShared(uint64_t amount, uint32_t index, const KeyPair& key, uint64_t out) {
  Transaction tx;
  tx.version = TRANSACTION_VERSION_2;
  tx.unlockTime = 0;
  tx.inputs = {MultisignatureInput{amount, 1, index, 0}};
  tx.outputs = {{out, KeyOutput{generateKeyPair().publicKey}}};
  addTransactionPublicKeyToExtra(tx.extra, generateKeyPair().publicKey);
  tx.signatures.assign(1, std::vector<Crypto::Signature>(1));
  Crypto::generate_signature(getObjectHash(static_cast<const TransactionPrefix&>(tx)), key.publicKey, key.secretKey, tx.signatures[0][0]);
  return tx;
}

std::vector<Coin> unspent(Node& node, const AccountKeys& owner, uint64_t amount) {
  std::unordered_set<Crypto::KeyImage> spent;
  for (uint32_t height = 1; height < node.height(); ++height) {
    std::list<Transaction> transactions;
    std::list<Crypto::Hash> missed;
    node.node->getTransactions(node.block(height).transactionHashes, transactions, missed);
    for (const Transaction& tx : transactions) {
      for (const TransactionInput& input : tx.inputs) {
        if (const auto* key = std::get_if<KeyInput>(&input.base())) {
          spent.insert(key->keyImage);
        }
      }
    }
  }
  std::vector<Coin> result;
  for (const Coin& coin : node.coins(owner, 3, node.height())) {
    KeyPair ephemeral;
    Crypto::KeyImage image;
    require(generate_key_image_helper(owner, coin.transactionKey, coin.indexInTransaction, ephemeral, image), "the coin has its image");
    if (coin.amount == amount && spent.count(image) == 0) {
      result.push_back(coin);
    }
  }
  return result;
}

}  // namespace

TEST("a payment cannot spend what is made in the same block, and the node goes on") {
  for (const uint32_t fork : {FAR, RICH_HEIGHT}) {
    const AccountKeys alice = newAccount();
    auto node = std::make_unique<Node>("own", true, fork);
    const std::vector<Coin> coins = enrich(*node, alice);

    // A sum nobody has had: the first output of it gets the number 0
    const uint64_t rare = coins[0].amount - 12345;
    const Transaction first = spend(alice, coins[0], {{rare, alice.address}, {12345, alice.address}});
    const Transaction second = [&] {
      std::vector<size_t> own;
      uint64_t money = 0;
      const Crypto::PublicKey key = getTransactionPublicKeyFromExtra(first.extra);
      require(lookup_acc_outs(alice, first, key, own, money), "the outputs are found");
      for (const size_t output : own) {
        if (first.outputs[output].amount == rare) {
          return payAll(alice, {rare, 0, std::get<KeyOutput>(first.outputs[output].target).key, key, output}, newAccount().address);
        }
      }
      throw std::runtime_error("there is no such output");
    }();

    // As the next block
    const Crypto::Hash tail = node->tail();
    difficulty_type difficulty = 0;
    Block block = node->next(alice.address, difficulty);
    name(block, {first, second});
    require(prove(block, difficulty), "the proof of work is found");
    CHECK(isRefused(node->take(pack(block, {first, second}))));
    CHECK(node->tail() == tail && node->pool() == 0);
    node->mine(alice.address);
    CHECK(node->tail() != tail);

    // In a branch that has more work
    Node other("own-other", true, fork);
    other.copy(*node);
    const auto theirs = other.mine(newAccount().address);
    Block next = other.next(alice.address, difficulty);
    name(next, {first, second});
    require(prove(next, difficulty), "the proof of work is found");
    node->mine(alice.address);
    const Crypto::Hash ours = node->tail();
    const uint32_t height = node->height();
    CHECK(!node->take(theirs).m_verification_failed && node->tail() == ours);
    CHECK(isRefused(node->take(pack(next, {first, second}))));
    CHECK(node->height() == height && node->tail() == ours && node->pool() == 0);
    node->mine(alice.address);
    CHECK(node->height() == height + 1);

    // One after another they are good
    for (const Transaction& tx : {first, second}) {
      block = node->next(alice.address, difficulty);
      name(block, {tx});
      require(prove(block, difficulty), "the proof of work is found");
      CHECK(node->take(pack(block, {tx})).m_added_to_main_chain);
    }
    compareWithNew(node, "own-new");
  }
}

TEST("a coin opened by a signature is spent once, and a late payment does not spoil the miner's blocks") {
  const AccountKeys alice = newAccount();
  auto node = std::make_unique<Node>("shared", true, RICH_HEIGHT);
  const std::vector<Coin> coins = enrich(*node, alice);
  const uint64_t fee = node->currency.minimumFee();
  const uint64_t sum = coins[0].amount;
  const KeyPair key = generateKeyPair();
  const Transaction made = toShared(alice, coins[0], sum, key.publicKey);
  const Transaction spent = fromShared(sum, 0, key, sum);

  // Made and spent in one block
  const Crypto::Hash tail = node->tail();
  difficulty_type difficulty = 0;
  Block block = node->next(alice.address, difficulty);
  name(block, {made, spent});
  require(prove(block, difficulty), "the proof of work is found");
  CHECK(isRefused(node->take(pack(block, {made, spent}))) && node->tail() == tail);

  // First made, then spent twice at once
  block = node->next(alice.address, difficulty);
  name(block, {made});
  require(prove(block, difficulty), "the proof of work is found");
  CHECK(node->take(pack(block, {made})).m_added_to_main_chain);
  block = node->next(alice.address, difficulty);
  const Transaction again = fromShared(sum, 0, key, sum);
  name(block, {spent, again});
  require(prove(block, difficulty), "the proof of work is found");
  CHECK(isRefused(node->take(pack(block, {spent, again}))));

  // This node knows one payment, and somebody has mined the other one
  const Transaction ours = fromShared(sum, 0, key, sum - fee);
  CHECK(node->send(ours).m_added_to_pool);
  block = node->next(alice.address, difficulty);
  CHECK(block.transactionHashes.size() == 1);
  Node other("shared-other", true, RICH_HEIGHT);
  other.copy(*node);
  block = other.next(alice.address, difficulty);
  name(block, {spent});
  require(prove(block, difficulty), "the proof of work is found");
  CHECK(node->take(pack(block, {spent})).m_added_to_main_chain);
  CHECK(node->next(alice.address, difficulty).transactionHashes.empty());
  node->mine(alice.address, 2);
  compareWithNew(node, "shared-new");
}

TEST("a payment waits in the pool while its coin is too young, also after blocks have been taken off") {
  Node node("young", true, RICH_HEIGHT);
  const AccountKeys alice = newAccount();
  const AccountKeys miner = newAccount();
  enrich(node, alice);
  node.mine(miner.address);
  const uint32_t made = node.height() - 1;
  const Coin coin = biggest(node.coins(miner, made, made + 1));
  node.mine(alice.address, node.currency.minedMoneyUnlockWindowAt(made) - 1);
  CHECK(node.send(pay(miner, coin, alice.address, node.currency.minimumFee())).m_added_to_pool);
  difficulty_type difficulty = 0;
  CHECK(node.next(alice.address, difficulty).transactionHashes.size() == 1);

  node.node->rollback(2);
  CHECK(node.pool() == 1 && node.next(alice.address, difficulty).transactionHashes.empty());
  node.mine(alice.address);
  CHECK(node.pool() == 1);
  node.mine(alice.address);
  CHECK(node.next(alice.address, difficulty).transactionHashes.size() == 1);
  node.mine(alice.address);
  CHECK(node.pool() == 0);
}

// Everything in a block is changed at random, then the work is done honestly. Before the fork and after it, as the next block and as a branch
TEST("whatever is in a mined block, the node stays whole and goes on") {
  std::mt19937 random(seed);
  const auto below = [&](size_t limit) { return limit == 0 ? 0 : random() % limit; };
  const auto spoilBytes = [&](BinaryArray data) {
    for (size_t left = 1 + below(3); left > 0; --left) {
      const size_t place = below(data.size());
      switch (below(4)) {
      case 0: data[place] ^= 1 << below(8); break;
      case 1: data[place] = static_cast<uint8_t>(random()); break;
      case 2: data.erase(data.begin() + place, data.begin() + std::min(data.size(), place + 1 + below(40))); break;
      default: data.insert(data.begin() + place, data.begin() + place, data.begin() + std::min(data.size(), place + 1 + below(40)));
      }
    }
    return data;
  };

  size_t refused = 0;
  size_t taken = 0;
  for (const uint32_t fork : {FAR, RICH_HEIGHT}) {
    const AccountKeys alice = newAccount();
    auto node = std::make_unique<Node>("random", true, fork);
    std::vector<Coin> coins = enrich(*node, alice);
    node->mine(alice.address, static_cast<uint32_t>(node->currency.timestampCheckWindow()));  // the very first blocks may have any time
    const uint64_t sum = coins[0].amount;
    uint32_t shared = 0;
    const KeyPair key = generateKeyPair();

    for (size_t round = 0; round < rounds && coins.size() > 4; ++round) {
      Crypto::Hash tail = node->tail();
      const uint32_t height = node->height();
      difficulty_type difficulty = 0;
      Block block = node->next(alice.address, difficulty);

      // Payments that would be good, most of them
      std::vector<Transaction> payments;
      const Transaction first = payAll(alice, coins[0], alice.address);
      const Transaction makes = toShared(alice, coins[1], sum, key.publicKey);
      const std::vector<Transaction> all{first, makes, payAll(alice, coins[0], alice.address), fromShared(sum, shared, key, sum),
        payAll(alice, coins[2], alice.address), first, pay(alice, coins[3], alice.address, 1, {coins[2]})};
      for (const Transaction& tx : all) {
        if (below(3) == 0) {
          payments.push_back(tx);
        }
      }
      std::shuffle(payments.begin(), payments.end(), random);
      for (Transaction& tx : payments) {
        if (below(4) == 0) {
          Transaction changed;
          if (fromBinaryArray(changed, spoilBytes(toBinaryArray(tx)))) {
            tx = changed;
          }
        }
      }
      name(block, payments);
      Transaction& miner = block.baseTransaction;
      switch (below(30)) {
      case 0: miner.outputs.back().amount += below(3) - 1; break;
      case 1: miner.outputs.clear(); break;
      case 2: miner.outputs.push_back({sum, MultisignatureOutput{{key.publicKey}, 1, 0}}); break;
      case 3: miner.unlockTime = below(2) == 0 ? 0 : random(); break;
      case 4: miner.inputs = {KeyInput{sum, {0}, Crypto::KeyImage{}}}; break;
      case 5: miner.inputs.push_back(BaseInput{height}); break;
      case 6: miner = node->block(1 + below(height - 1)).baseTransaction; break;
      case 7: miner.version = static_cast<uint8_t>(below(4)); break;
      case 8: block.transactionHashes.insert(block.transactionHashes.begin() + below(block.transactionHashes.size() + 1), getObjectHash(miner)); break;
      case 9: miner.extra = spoilBytes(miner.extra); break;
      case 10: block.timestamp = below(2) == 0 ? below(1000000) : UINT64_MAX / (1 + below(100)); break;
      default: break;
      }
      if (below(10) == 0) {
        block.previousBlockHash = node->block(static_cast<uint32_t>(height - 1 - below(4))).previousBlockHash;
      }

      block_complete_entry entry;
      try {
        if (!prove(block, difficulty)) {
          continue;
        }
        entry = pack(block, payments);
      } catch (const std::exception&) {
        continue;  // it cannot even be written down
      }
      // The block may come as the end of another branch: the one it stands on is not in our chain any more
      const bool isBranch = below(5) == 0;
      if (isBranch) {
        const block_complete_entry parent = node->entry(height - 1);
        node->node->rollback(1);
        node->mine(newAccount().address);
        tail = node->tail();
        node->take(parent);
        CHECK(node->tail() == tail && node->height() == height);
      } else if (below(3) == 0) {
        node->node->prepareBlocks({&entry, 1});
      }
      try {
        node->take(entry);
      } catch (const std::exception& e) {
        std::cout << "    round " << round << ": " << e.what() << std::endl;
        CHECK(false);
      }

      if (node->tail() == tail) {
        ++refused;
        CHECK(node->height() == height);
      } else {
        ++taken;
        CHECK(node->height() == height + 1);
        if (below(3) == 0) {
          node->node->rollback(1);
          CHECK(node->height() == height && (node->tail() == tail) != isBranch);
        }
      }
      if (round % 16 == 15) {
        // An honest one, with whatever has come to the pool
        node->mine(alice.address);
        coins = unspent(*node, alice, sum);
        shared = static_cast<uint32_t>(below(4));
      }
    }
    compareWithNew(node, "random-new");
  }
  if (rounds > 200) {
    std::cout << "    refused " << refused << ", taken " << taken << std::endl;
  }
  const size_t enough = std::min<size_t>(rounds, 200);
  CHECK(refused > enough / 5 && taken > enough / 10);
}

int main(int argc, char** argv) {
  rounds = argc > 1 ? std::stoul(argv[1]) : rounds;
  seed = argc > 2 ? static_cast<unsigned>(std::stoul(argv[2])) : seed;
  return check::run();
}
