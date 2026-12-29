// A node with a chain of its own and coins on it: mining, payments, other branches. For the checks that need real money.
#pragma once

#include "check.h"
#include "check_log.h"
#include "check_node.h"

#include <algorithm>
#include <filesystem>
#include <list>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Common/StringTools.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/MinerConfig.h"
#include "CryptoNoteCore/VerificationContext.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"

namespace check {

using namespace CryptoNote;

// Stops the case: the rest makes no sense
inline void require(bool ok, const char* what) {
  if (!ok) {
    throw std::runtime_error(what);
  }
}

constexpr uint32_t UNLOCK = static_cast<uint32_t>(parameters::CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW);

inline AccountKeys newAccount() {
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
  explicit Node(const std::string& name, bool fresh = true, uint32_t argon2Height = parameters::ARGON2_HEIGHT_TESTNET,
      uint32_t mostWorkHeight = parameters::MOST_WORK_HEIGHT_TESTNET) :
      folder(std::filesystem::temp_directory_path() / ("soldo-check-coins-" + name)),
      currency(CurrencyBuilder(log()).testnet(true).argon2Height(argon2Height).mostWorkHeight(mostWorkHeight).currency()),
      node(std::make_unique<core>(currency, nullptr, log())) {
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
    require(prove(fresh, difficulty), "the proof of work is found");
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
inline Transaction spend(const AccountKeys& owner, const Coin& coin, const std::vector<TransactionDestinationEntry>& to, const std::vector<Coin>& others = {}) {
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
  require(constructTransaction(owner, {source}, to, {}, tx, 0, log()), "the transaction is made");
  return tx;
}

// The whole coin without the fee
inline Transaction pay(const AccountKeys& owner, const Coin& coin, const AccountPublicAddress& to, uint64_t fee, const std::vector<Coin>& others = {}) {
  return spend(owner, coin, {{coin.amount - fee, to}}, others);
}

// The same outputs, key for key, paid with another coin. Only one of the two payments can ever be spent.
inline Transaction twin(const Transaction& payment, const AccountKeys& owner, const Coin& coin) {
  Transaction result = payment;
  KeyPair ephemeral;
  KeyInput input;
  input.amount = coin.amount;
  input.outputIndexes = {coin.globalIndex};
  require(generate_key_image_helper(owner, coin.transactionKey, coin.indexInTransaction, ephemeral, input.keyImage), "the coin has its image");
  result.inputs = {input};
  result.signatures.assign(1, std::vector<Crypto::Signature>(1));
  Crypto::generate_ring_signature(getObjectHash(static_cast<const TransactionPrefix&>(result)), input.keyImage, {&coin.key}, ephemeral.secretKey, 0,
    result.signatures[0].data());
  return result;
}

inline Coin biggest(const std::vector<Coin>& coins) {
  require(!coins.empty(), "there is a coin");
  return *std::max_element(coins.begin(), coins.end(), [](const Coin& a, const Coin& b) { return a.amount < b.amount; });
}

inline bool isRefused(const block_verification_context& result) { return result.m_verification_failed && !result.m_added_to_main_chain; }

constexpr size_t PARTS = 20;
constexpr uint32_t RICH_HEIGHT = UNLOCK + 4;

// The rewards of the first thousand blocks are locked for months, only the very first one is not. It is changed for equal coins.
inline std::vector<Coin> enrich(Node& node, const AccountKeys& owner) {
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

}
