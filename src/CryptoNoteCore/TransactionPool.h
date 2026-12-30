// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//
// The transactions that wait for a block. A stranger can send as many of them as they like, so there is a limit, and what pays better
// pushes out what pays worse.
#pragma once

#include <ctime>
#include <functional>
#include <list>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Common/MultiIndex.h"
#include "Common/ObserverManager.h"
#include "CryptoNoteCore/BlockchainIndices.h"
#include "CryptoNoteCore/CryptoNoteBasic.h"
#include "CryptoNoteCore/Currency.h"
#include "CryptoNoteCore/ITimeProvider.h"
#include "CryptoNoteCore/ITransactionValidator.h"
#include "CryptoNoteCore/ITxPoolObserver.h"
#include "CryptoNoteCore/VerificationContext.h"
#include "Logging/LoggerRef.h"

namespace CryptoNote {

class ISerializer;

class tx_memory_pool {
public:
  tx_memory_pool(const Currency& currency, ITransactionValidator& validator, ITimeProvider& timeProvider, Logging::ILogger& logger);

  bool addObserver(ITxPoolObserver* observer) { return m_observerManager.add(observer); }
  bool removeObserver(ITxPoolObserver* observer) { return m_observerManager.remove(observer); }

  // The pool survives a restart in a file
  bool init(const std::string& folder);
  bool deinit();
  void on_idle();

  // Transactions of blocks are taken without a fee and past the limits: whether they are good is decided with the block.
  bool add_tx(const Transaction& tx, const Crypto::Hash& id, size_t blobSize, tx_verification_context& result, bool keptByBlock);
  bool add_tx(const Transaction& tx, tx_verification_context& result, bool keptByBlock);
  // Gives the transaction and forgets it
  bool take_tx(const Crypto::Hash& id, Transaction& tx, size_t& blobSize, uint64_t& fee);

  // Chooses what to put into the next block
  bool fill_block_template(Block& block, size_t medianSize, size_t maxCumulativeSize, uint64_t alreadyGeneratedCoins, size_t& totalSize, uint64_t& fee);

  bool have_tx(const Crypto::Hash& id) const;
  size_t get_transactions_count() const;
  void get_transactions(std::list<Transaction>& txs) const;
  // What has come and what has gone since the other side knew these
  void get_difference(const std::vector<Crypto::Hash>& known, std::vector<Crypto::Hash>& added, std::vector<Crypto::Hash>& deleted) const;
  bool getTransactionIdsByPaymentId(const Crypto::Hash& paymentId, std::vector<Crypto::Hash>& transactionIds);
  bool getTransactionIdsByTimestamp(uint64_t timestampBegin, uint64_t timestampEnd, uint32_t limit, std::vector<Crypto::Hash>& hashes, uint64_t& count);
  std::string print_pool(bool isShort) const;

  template <typename Ids, typename Transactions, typename Missed>
  void getTransactions(const Ids& ids, Transactions& txs, Missed& missed) const {
    const Lock lock(m_lock);
    for (const auto& id : ids) {
      const auto found = m_transactions.find(id);
      if (found == m_transactions.end()) {
        missed.push_back(id);
      } else {
        txs.push_back(found->tx);
      }
    }
  }

  // For those who need the pool and the chain not to change between two questions. The pool goes first.
  void lock() const { m_lock.lock(); }
  void unlock() const { m_lock.unlock(); }
  std::unique_lock<std::recursive_mutex> obtainGuard() const { return std::unique_lock<std::recursive_mutex>(m_lock); }

  void serialize(ISerializer& s);

  // The validator remembers here what it has already checked
  struct TransactionCheckInfo {
    BlockInfo maxUsedBlock;
    BlockInfo lastFailedBlock;
  };

  struct TransactionDetails : public TransactionCheckInfo {
    Crypto::Hash id;
    Transaction tx;
    size_t blobSize = 0;
    uint64_t fee = 0;
    bool keptByBlock = false;
    time_t receiveTime = 0;
  };

private:
  using Lock = std::lock_guard<std::recursive_mutex>;
  using MultisignatureOutputId = std::pair<uint64_t, uint64_t>;

  struct PaysBetter {
    bool operator()(const TransactionDetails& a, const TransactionDetails& b) const;
  };
  struct ById {};
  struct ByProfit {};
  using Container = Common::MultiIndex<TransactionDetails,
    Common::HashedUnique<ById, &TransactionDetails::id>,
    Common::Ordered<ByProfit, std::identity{}, PaysBetter>>;

  bool refuse(tx_verification_context& result, const Crypto::Hash& id, const std::string& why) const;
  bool isReady(const TransactionDetails& details, TransactionCheckInfo& info) const;
  bool makeRoomFor(const TransactionDetails& details);
  bool insert(TransactionDetails&& details);
  Container::iterator remove(Container::iterator place);
  bool removeExpired();
  bool haveLiveRivals(const Transaction& tx, std::vector<Crypto::Hash>& dead) const;
  void clear();

  const Currency& m_currency;
  ITransactionValidator& m_validator;
  ITimeProvider& m_timeProvider;
  Logging::LoggerRef logger;
  Tools::ObserverManager<ITxPoolObserver> m_observerManager;
  mutable std::recursive_mutex m_lock;
  std::string m_folder;
  time_t m_lastCleaning = 0;

  Container m_transactions;
  size_t m_totalBlobSize = 0;

  // Everything below follows from the transactions
  std::unordered_map<Crypto::KeyImage, std::unordered_set<Crypto::Hash>> m_keyImages;
  std::set<MultisignatureOutputId> m_spentOutputs;
  PaymentIdIndex m_paymentIdIndex;
  TimestampTransactionsIndex m_timestampIndex;
  std::unordered_map<Crypto::Hash, uint64_t> m_ttlIndex;

  // So that the neighbours do not bring back what has just expired
  std::unordered_map<Crypto::Hash, uint64_t> m_recentlyDeleted;
};

}
