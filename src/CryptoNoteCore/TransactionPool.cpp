// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers

#include "TransactionPool.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <sstream>

#include "Common/Util.h"
#include "Common/int-util.h"
#include "CryptoNoteBasicImpl.h"
#include "CryptoNoteConfig.h"
#include "CryptoNoteFormatUtils.h"
#include "CryptoNoteTools.h"
#include "Serialization/BinarySerializationTools.h"
#include "Serialization/SerializationTools.h"
#include "TransactionExtra.h"

using namespace Logging;

namespace CryptoNote {

namespace {

constexpr time_t CLEANING_INTERVAL = 60;
constexpr uint8_t FILE_VERSION = 1;

// The time may be anything the sender has written, and the standard function returns nothing for what is too far away
std::string timeText(uint64_t time) {
  const std::time_t value = static_cast<std::time_t>(time);
  const char* const text = std::ctime(&value);
  return text == nullptr ? std::to_string(time) : std::string(text, std::strcspn(text, "\n"));
}

// Some transactions have no fee and live only until this moment. 0 - it is an ordinary one.
uint64_t timeToLive(const Transaction& tx) {
  std::vector<TransactionExtraField> fields;
  parseTransactionExtra(tx.extra, fields);
  TransactionExtraTTL ttl;
  return findTransactionExtraFieldByType(fields, ttl) ? ttl.ttl : 0;
}

// The transactions of one block must not spend the same
class SpentInBlock {
public:
  // False: something is spent already, nothing has been added
  bool add(const Transaction& tx) {
    for (const TransactionInput& input : tx.inputs) {
      if (const auto* key = std::get_if<KeyInput>(&input.base())) {
        if (m_keyImages.count(key->keyImage) != 0) {
          return false;
        }
      } else if (const auto* multisignature = std::get_if<MultisignatureInput>(&input.base())) {
        if (m_outputs.count({multisignature->amount, multisignature->outputIndex}) != 0) {
          return false;
        }
      }
    }
    for (const TransactionInput& input : tx.inputs) {
      if (const auto* key = std::get_if<KeyInput>(&input.base())) {
        m_keyImages.insert(key->keyImage);
      } else if (const auto* multisignature = std::get_if<MultisignatureInput>(&input.base())) {
        m_outputs.insert({multisignature->amount, multisignature->outputIndex});
      }
    }
    return true;
  }

private:
  std::unordered_set<Crypto::KeyImage> m_keyImages;
  std::set<std::pair<uint64_t, uint64_t>> m_outputs;
};

}

// More for a byte, then the smaller, then the older
bool tx_memory_pool::PaysBetter::operator()(const TransactionDetails& a, const TransactionDetails& b) const {
  // a.fee / a.blobSize > b.fee / b.blobSize without division
  uint64_t aHigh = 0;
  const uint64_t aLow = mul128(a.fee, b.blobSize, &aHigh);
  uint64_t bHigh = 0;
  const uint64_t bLow = mul128(b.fee, a.blobSize, &bHigh);
  if (aHigh != bHigh) {
    return aHigh > bHigh;
  }
  if (aLow != bLow) {
    return aLow > bLow;
  }
  return a.blobSize != b.blobSize ? a.blobSize < b.blobSize : a.receiveTime < b.receiveTime;
}

tx_memory_pool::tx_memory_pool(const Currency& currency, ITransactionValidator& validator, ITimeProvider& timeProvider, ILogger& log) :
  m_currency(currency), m_validator(validator), m_timeProvider(timeProvider), logger(log, "txpool") {
}

// --------------------------------------------------------------------------------------------------------------------
// COMING AND GOING
// --------------------------------------------------------------------------------------------------------------------

bool tx_memory_pool::refuse(tx_verification_context& result, const Crypto::Hash& id, const std::string& why) const {
  logger(INFO) << "Transaction " << id << " is refused: " << why;
  result.m_verification_failed = true;
  return false;
}

bool tx_memory_pool::add_tx(const Transaction& tx, tx_verification_context& result, bool keptByBlock) {
  Crypto::Hash id = NULL_HASH;
  size_t blobSize = 0;
  getObjectHash(tx, id, blobSize);
  return add_tx(tx, id, blobSize, result, keptByBlock);
}

bool tx_memory_pool::add_tx(const Transaction& tx, const Crypto::Hash& id, size_t blobSize, tx_verification_context& result, bool keptByBlock) {
  if (!check_inputs_types_supported(tx)) {
    return refuse(result, id, "inputs of an unknown type");
  }
  const uint64_t inputs = m_currency.getTransactionAllInputsAmount(tx);
  const uint64_t outputs = get_outs_money_amount(tx);
  if (outputs > inputs) {
    return refuse(result, id, "it spends " + m_currency.formatAmount(outputs) + " and has " + m_currency.formatAmount(inputs));
  }

  const uint64_t fee = inputs - outputs;
  const uint64_t ttl = timeToLive(tx);
  const bool isFusion = fee == 0 && m_currency.isFusionTransaction(tx, blobSize);

  TransactionDetails details;
  std::vector<Crypto::Hash> deadRivals;
  if (!keptByBlock) {
    if (ttl != 0) {
      const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
      if (ttl <= now) {
        return refuse(result, id, "its time to live has passed");
      }
      if (ttl - now > m_currency.mempoolTxLiveTime() + m_currency.blockFutureTimeLimit()) {
        return refuse(result, id, "its time to live is too long");
      }
      if (fee != 0) {
        return refuse(result, id, "there is a fee and a time to live, it may have only one of them");
      }
    } else if (!isFusion && fee < m_currency.minimumFee()) {
      result.m_tx_fee_too_small = true;
      return refuse(result, id, "the fee is " + m_currency.formatAmount(fee) + ", the least one is " + m_currency.formatAmount(m_currency.minimumFee()));
    }

    // From the cheap checks to the expensive ones: whoever wants to load us pays for it too
    if (tx.extra.size() > parameters::MEMPOOL_TX_EXTRA_LIMIT) {
      return refuse(result, id, "its extra is too big, " + std::to_string(tx.extra.size()) + " bytes");
    }
    if (!m_validator.checkTransactionSize(blobSize)) {
      return refuse(result, id, "it is too big, " + std::to_string(blobSize) + " bytes");
    }
    if (hasDuplicateRingMembers(tx)) {
      return refuse(result, id, "it names the same output twice in one ring");
    }
    if (haveLiveRivals(tx, deadRivals)) {
      return refuse(result, id, "another one in the pool spends the same");
    }
    if (!m_validator.checkTransactionInputs(tx, details.maxUsedBlock)) {
      return refuse(result, id, "wrong inputs");
    }
  }

  details.id = id;
  details.tx = tx;
  details.blobSize = blobSize;
  details.fee = fee;
  details.keptByBlock = keptByBlock;
  details.receiveTime = m_timeProvider.now();

  if (!deadRivals.empty()) {
    {
      const Lock lock(m_lock);
      for (const Crypto::Hash& rival : deadRivals) {
        if (const auto place = m_transactions.find(rival); place != m_transactions.end()) {
          logger(INFO) << "Transaction " << rival << " has gone wrong since the chain was rebuilt, " << id << " takes its place";
          remove(place);
        }
      }
    }
    m_observerManager.notify(&ITxPoolObserver::txDeletedFromPool);
  }

  const Lock lock(m_lock);
  if (!keptByBlock) {
    // Neither is a fault of the sender
    if (m_recentlyDeleted.count(id) != 0) {
      logger(INFO) << "Trying to add recently deleted transaction. Ignore: " << id;
      return true;
    }
    if (!makeRoomFor(details)) {
      logger(INFO) << "Pool is full, transaction is not better than those already here: " << id;
      return true;
    }
  }
  if (!insert(std::move(details))) {
    logger(ERROR, BRIGHT_RED) << "transaction already exists at inserting in memory pool";
    return false;
  }

  result.m_added_to_pool = true;
  result.m_should_be_relayed = !keptByBlock && (fee > 0 || isFusion || ttl != 0);
  result.m_verification_failed = false;
  return true;
}

bool tx_memory_pool::take_tx(const Crypto::Hash& id, Transaction& tx, size_t& blobSize, uint64_t& fee) {
  const Lock lock(m_lock);
  const auto place = m_transactions.find(id);
  if (place == m_transactions.end()) {
    return false;
  }
  tx = place->tx;
  blobSize = place->blobSize;
  fee = place->fee;
  remove(place);
  return true;
}

// The transaction together with everything that follows from it
bool tx_memory_pool::insert(TransactionDetails&& details) {
  const auto [place, isNew] = m_transactions.insert(std::move(details));
  if (!isNew) {
    return false;
  }

  m_totalBlobSize += place->blobSize;
  for (const TransactionInput& input : place->tx.inputs) {
    if (const auto* key = std::get_if<KeyInput>(&input.base())) {
      m_keyImages[key->keyImage].insert(place->id);
    } else if (const auto* multisignature = std::get_if<MultisignatureInput>(&input.base())) {
      if (!place->keptByBlock) {
        m_spentOutputs.insert({multisignature->amount, multisignature->outputIndex});
      }
    }
  }
  m_paymentIdIndex.add(place->tx);
  m_timestampIndex.add(place->receiveTime, place->id);
  if (const uint64_t ttl = timeToLive(place->tx)) {
    m_ttlIndex.emplace(place->id, ttl);
  }
  return true;
}

tx_memory_pool::Container::iterator tx_memory_pool::remove(Container::iterator place) {
  m_totalBlobSize -= place->blobSize;
  for (const TransactionInput& input : place->tx.inputs) {
    if (const auto* key = std::get_if<KeyInput>(&input.base())) {
      const auto users = m_keyImages.find(key->keyImage);
      if (users != m_keyImages.end()) {
        users->second.erase(place->id);
        if (users->second.empty()) {
          m_keyImages.erase(users);
        }
      }
    } else if (const auto* multisignature = std::get_if<MultisignatureInput>(&input.base())) {
      if (!place->keptByBlock) {
        m_spentOutputs.erase({multisignature->amount, multisignature->outputIndex});
      }
    }
  }
  m_paymentIdIndex.remove(place->tx);
  m_timestampIndex.remove(place->receiveTime, place->id);
  m_ttlIndex.erase(place->id);
  return m_transactions.erase(place);
}

// Those in the pool that spend the same. A ring names coins by their numbers, and the numbers move when the chain goes over to another branch: such
// a payment will never get into a block, but it lay here for hours, and its owner could not pay with the same coins again.
bool tx_memory_pool::haveLiveRivals(const Transaction& tx, std::vector<Crypto::Hash>& dead) const {
  const Lock lock(m_lock);
  for (const TransactionInput& input : tx.inputs) {
    if (const auto* multisignature = std::get_if<MultisignatureInput>(&input.base())) {
      if (m_spentOutputs.count({multisignature->amount, multisignature->outputIndex}) != 0) {
        return true;
      }
    } else if (const auto* key = std::get_if<KeyInput>(&input.base())) {
      const auto users = m_keyImages.find(key->keyImage);
      if (users == m_keyImages.end()) {
        continue;
      }
      for (const Crypto::Hash& id : users->second) {
        if (std::find(dead.begin(), dead.end(), id) != dead.end()) {
          continue;
        }
        const auto place = m_transactions.find(id);
        TransactionCheckInfo info(*place);
        if (isReady(*place, info)) {
          return true;
        }
        dead.push_back(id);
      }
    }
  }
  return false;
}

// Frees the place by dropping the least profitable transactions, but only for a more profitable newcomer: otherwise a flood of the
// cheapest ones would push out everybody else.
bool tx_memory_pool::makeRoomFor(const TransactionDetails& details) {
  size_t count = m_transactions.size();
  size_t bytes = m_totalBlobSize;
  const auto fits = [&] {
    return count < parameters::MEMPOOL_TX_COUNT_LIMIT && bytes + details.blobSize <= parameters::MEMPOOL_TX_BYTES_LIMIT;
  };

  std::vector<Crypto::Hash> victims;
  const auto& byProfit = m_transactions.get<ByProfit>();
  for (auto it = byProfit.rbegin(); it != byProfit.rend() && !fits(); ++it) {
    if (it->keptByBlock) {
      continue;
    }
    if (!PaysBetter()(details, *it)) {
      return false;
    }
    victims.push_back(it->id);
    --count;
    bytes -= it->blobSize;
  }
  if (!fits()) {
    return false;
  }

  for (const Crypto::Hash& victim : victims) {
    logger(DEBUGGING) << "Tx " << victim << " removed from full tx pool";
    remove(m_transactions.find(victim));
  }
  return true;
}

void tx_memory_pool::on_idle() {
  if (m_timeProvider.now() - m_lastCleaning > CLEANING_INTERVAL) {
    removeExpired();
    m_lastCleaning = m_timeProvider.now();
  }
}

bool tx_memory_pool::removeExpired() {
  bool isRemoved = false;
  {
    const Lock lock(m_lock);
    const uint64_t now = m_timeProvider.now();
    std::erase_if(m_recentlyDeleted, [&](const auto& item) {
      return now - item.second > m_currency.numberOfPeriodsToForgetTxDeletedFromPool() * m_currency.mempoolTxLiveTime();
    });

    for (auto it = m_transactions.begin(); it != m_transactions.end();) {
      const uint64_t age = now - it->receiveTime;
      const auto ttl = m_ttlIndex.find(it->id);
      const bool isOld = age > (it->keptByBlock ? m_currency.mempoolTxFromAltBlockLiveTime() : m_currency.mempoolTxLiveTime());
      const bool isExpired = isOld || (ttl != m_ttlIndex.end() && ttl->second <= now);
      // Its coins have been spent in a block by another transaction, or by this one while the pool was lying in the file
      const bool isSpent = !it->keptByBlock && m_validator.haveSpentInputs(it->tx);
      if (!isExpired && !isSpent) {
        ++it;
        continue;
      }
      logger(TRACE) << "Tx " << it->id << " removed from tx pool, " << (isSpent ? "its coins have been spent" : "it is too old") << ", age: " << age;
      if (isExpired) {
        m_recentlyDeleted.emplace(it->id, now);
      }
      it = remove(it);
      isRemoved = true;
    }
  }

  if (isRemoved) {
    m_observerManager.notify(&ITxPoolObserver::txDeletedFromPool);
  }
  return isRemoved;
}

// --------------------------------------------------------------------------------------------------------------------
// FOR A NEW BLOCK
// --------------------------------------------------------------------------------------------------------------------

bool tx_memory_pool::isReady(const TransactionDetails& details, TransactionCheckInfo& info) const {
  return m_validator.checkTransactionInputs(details.tx, info.maxUsedBlock, info.lastFailedBlock) && !m_validator.haveSpentInputs(details.tx);
}

bool tx_memory_pool::fill_block_template(Block& block, size_t medianSize, size_t maxCumulativeSize, uint64_t, size_t& totalSize, uint64_t& fee) {
  const Lock lock(m_lock);
  const size_t sizeLimit = std::min(125 * medianSize / 100 - m_currency.minerTxBlobReservedSize(), maxCumulativeSize);
  totalSize = 0;
  fee = 0;
  SpentInBlock spent;
  block.transactionHashes.clear();

  auto& byProfit = m_transactions.get<ByProfit>();
  const auto tryAdd = [&](auto place, size_t limit) {
    // A transaction with a time to live may expire before the block is found. One with a repeat in a ring comes here only from an old block
    if (m_ttlIndex.count(place->id) != 0 || totalSize + place->blobSize > limit || hasDuplicateRingMembers(place->tx)) {
      return;
    }
    TransactionCheckInfo info(*place);
    const bool isGood = isReady(*place, info);
    byProfit.modify(place, [&](TransactionCheckInfo& kept) { kept = info; });
    if (isGood && spent.add(place->tx)) {
      block.transactionHashes.push_back(place->id);
      totalSize += place->blobSize;
      fee += place->fee;
    }
  };

  // Those that gather small coins together pay nothing and are useful for everybody: they have a share of the block
  for (auto it = byProfit.end(); it != byProfit.begin();) {
    --it;
    if (it->fee != 0) {
      break;
    }
    tryAdd(it, m_currency.fusionTxMaxSize());
  }
  for (auto it = byProfit.begin(); it != byProfit.end(); ++it) {
    tryAdd(it, it->fee == 0 ? medianSize : sizeLimit);
  }
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// QUESTIONS
// --------------------------------------------------------------------------------------------------------------------

bool tx_memory_pool::have_tx(const Crypto::Hash& id) const {
  const Lock lock(m_lock);
  return m_transactions.count(id) != 0;
}

size_t tx_memory_pool::get_transactions_count() const {
  const Lock lock(m_lock);
  return m_transactions.size();
}

void tx_memory_pool::get_transactions(std::list<Transaction>& txs) const {
  const Lock lock(m_lock);
  for (const TransactionDetails& details : m_transactions) {
    txs.push_back(details.tx);
  }
}

void tx_memory_pool::get_difference(const std::vector<Crypto::Hash>& known, std::vector<Crypto::Hash>& added, std::vector<Crypto::Hash>& deleted) const {
  const Lock lock(m_lock);
  std::unordered_set<Crypto::Hash> gone(known.begin(), known.end());
  added.clear();
  for (const TransactionDetails& details : m_transactions) {
    TransactionCheckInfo info(details);
    if (isReady(details, info) && gone.erase(details.id) == 0) {
      added.push_back(details.id);
    }
  }
  deleted.assign(gone.begin(), gone.end());
}

bool tx_memory_pool::getTransactionIdsByPaymentId(const Crypto::Hash& paymentId, std::vector<Crypto::Hash>& transactionIds) {
  const Lock lock(m_lock);
  return m_paymentIdIndex.find(paymentId, transactionIds);
}

bool tx_memory_pool::getTransactionIdsByTimestamp(uint64_t timestampBegin, uint64_t timestampEnd, uint32_t limit, std::vector<Crypto::Hash>& hashes, uint64_t& count) {
  const Lock lock(m_lock);
  return m_timestampIndex.find(timestampBegin, timestampEnd, limit, hashes, count);
}

std::string tx_memory_pool::print_pool(bool isShort) const {
  const Lock lock(m_lock);
  std::ostringstream text;
  for (const TransactionDetails& details : m_transactions.get<ByProfit>()) {
    text << "id: " << details.id << '\n';
    if (!isShort) {
      text << storeToJson(details.tx) << '\n';
    }
    text << "blobSize: " << details.blobSize
         << "\nfee: " << m_currency.formatAmount(details.fee)
         << "\nkeptByBlock: " << (details.keptByBlock ? 'T' : 'F')
         << "\nmax_used_block_height: " << details.maxUsedBlock.height
         << "\nmax_used_block_id: " << details.maxUsedBlock.id
         << "\nlast_failed_height: " << details.lastFailedBlock.height
         << "\nlast_failed_id: " << details.lastFailedBlock.id
         << "\nreceived: " << timeText(details.receiveTime) << '\n';
    const auto ttl = m_ttlIndex.find(details.id);
    if (ttl != m_ttlIndex.end()) {
      text << "TTL: " << timeText(ttl->second) << '\n';
    }
    text << '\n';
  }
  return text.str();
}

// --------------------------------------------------------------------------------------------------------------------
// THE FILE
// --------------------------------------------------------------------------------------------------------------------

bool tx_memory_pool::init(const std::string& folder) {
  const Lock lock(m_lock);
  m_folder = folder;
  const std::string file = folder + "/" + m_currency.txPoolFileName();
  std::error_code ignored;
  if (std::filesystem::exists(file, ignored) && !loadFromBinaryFile(*this, file)) {
    // Not a disaster: the neighbours will tell about the transactions again
    logger(ERROR) << "Failed to load memory pool from file " << file;
    clear();
  }
  return true;
}

bool tx_memory_pool::deinit() {
  const Lock lock(m_lock);
  if (!Tools::create_directories_if_necessary(m_folder)) {
    logger(INFO) << "Failed to create data directory: " << m_folder;
    return false;
  }
  const std::string file = m_folder + "/" + m_currency.txPoolFileName();
  if (!storeToBinaryFile(*this, file)) {
    logger(INFO) << "Failed to serialize memory pool to file " << file;
  }
  return true;
}

void tx_memory_pool::clear() {
  m_transactions.clear();
  m_totalBlobSize = 0;
  m_keyImages.clear();
  m_spentOutputs.clear();
  m_paymentIdIndex.clear();
  m_timestampIndex.clear();
  m_ttlIndex.clear();
  m_recentlyDeleted.clear();
}

void serialize(tx_memory_pool::TransactionDetails& details, ISerializer& s) {
  s(details.id, "id");
  s(details.blobSize, "blobSize");
  s(details.fee, "fee");
  s(details.tx, "tx");
  s(details.maxUsedBlock.height, "maxUsedBlock.height");
  s(details.maxUsedBlock.id, "maxUsedBlock.id");
  s(details.lastFailedBlock.height, "lastFailedBlock.height");
  s(details.lastFailedBlock.id, "lastFailedBlock.id");
  s(details.keptByBlock, "keptByBlock");
  uint64_t receiveTime = static_cast<uint64_t>(details.receiveTime);
  s(receiveTime, "receiveTime");
  details.receiveTime = static_cast<time_t>(receiveTime);
}

void tx_memory_pool::serialize(ISerializer& s) {
  uint8_t version = FILE_VERSION;
  s(version, "version");
  if (version != FILE_VERSION) {
    return;
  }

  const Lock lock(m_lock);
  if (s.type() == ISerializer::OUTPUT) {
    writeSequence<TransactionDetails>(m_transactions.begin(), m_transactions.end(), "transactions", s);
    s(m_keyImages, "m_spent_key_images");
    s(m_spentOutputs, "m_spentOutputs");
  } else {
    clear();
    std::vector<TransactionDetails> transactions;
    readSequence<TransactionDetails>(std::back_inserter(transactions), "transactions", s);
    for (TransactionDetails& details : transactions) {
      insert(std::move(details));
    }
    // They are made anew above, but they are in the file
    decltype(m_keyImages) keyImages;
    s(keyImages, "m_spent_key_images");
    decltype(m_spentOutputs) spentOutputs;
    s(spentOutputs, "m_spentOutputs");
  }
  s(m_recentlyDeleted, "m_recentlyDeletedTransactions");
}

}
