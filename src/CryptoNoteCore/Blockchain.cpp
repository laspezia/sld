// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers

#include "Blockchain.h"

#include <algorithm>
#include <chrono>
#include <ctime>

#include "BlockchainExplorer/BlockchainExplorerDataBuilder.h"
#include "Common/Math.h"
#include "Common/Util.h"
#include "CryptoNoteConfig.h"
#include "CryptoNoteTools.h"

using namespace Logging;

namespace CryptoNote {

namespace {

constexpr uint32_t IMPORT_DISPLAY_STEP = 100000;
constexpr size_t IMPORT_PORTION = 16 * 1024 * 1024;
constexpr size_t IMPORT_MAX_BLOCK = 256 * 1024 * 1024;
// After a deeper roll back the pool would be flooded, and the payments are coming again from the network anyway.
constexpr uint32_t ROLLBACK_KEEPS_PAYMENTS = 1000;

// New checkpoints are made at every such height, and only where nothing can change any more
constexpr uint32_t CHECKPOINT_STEP = 5000;
constexpr uint32_t CHECKPOINT_DEPTH = 1000;

uint64_t milliseconds(std::chrono::steady_clock::duration duration) {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(duration).count());
}

}

Blockchain::Blockchain(const Currency& currency, tx_memory_pool& pool, ILogger& log) :
  m_currency(currency), m_tx_pool(pool), m_checkpoints(log), logger(log, "Blockchain") {
}

// --------------------------------------------------------------------------------------------------------------------
// THE START AND THE END
// --------------------------------------------------------------------------------------------------------------------

bool Blockchain::init(const std::string& folder, bool loadExisting) {
  const Lock lock(m_blockchain_lock);
  if (!folder.empty() && !Tools::create_directories_if_necessary(folder)) {
    logger(ERROR, BRIGHT_RED) << "Failed to create data directory: " << folder;
    return false;
  }

  try {
    logger(INFO, BRIGHT_WHITE) << "Loading blockchain...";
    m_store = std::make_unique<ChainStore>(folder, m_currency.blocksFileName());
    m_blocks.attach(*m_store);
    if (loadExisting) {
      importBlocks();
    }
  } catch (const std::exception& e) {
    logger(ERROR, BRIGHT_RED) << e.what();
    return false;
  }

  if (m_blocks.empty()) {
    logger(INFO, BRIGHT_WHITE) << "Blockchain not loaded, generating genesis block.";
    block_verification_context bvc{};
    if (!pushBlock(m_currency.genesisBlock(), bvc)) {
      logger(ERROR, BRIGHT_RED) << "Failed to add genesis block to blockchain";
      return false;
    }
  } else if (m_store->blockHash(0) != m_currency.genesisBlockHash()) {
    logger(ERROR, BRIGHT_RED) << "Failed to init: genesis block mismatch. "
      "Probably you set --testnet flag with data dir with non-test blockchain or another network.";
    return false;
  }
  followCheckpoints();

  updateBlockSizeLimit();
  const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
  const uint64_t last = m_blocks.back().bl.timestamp;
  logger(INFO, BRIGHT_GREEN) << "Blockchain initialized. last block: " << m_blocks.size() - 1 << ", "
    << (last == 0 ? "" : Common::timeIntervalToString(now > last ? now - last : 0) + " time ago, ") << "current difficulty: " << getDifficultyForNextBlock();
  return true;
}

bool Blockchain::deinit() {
  assert(m_messageQueueList.empty());
  try {
    m_store->commit();
  } catch (const std::exception& e) {
    logger(ERROR, BRIGHT_RED) << e.what();
    return false;
  }
  return true;
}

// The chain has been taken by the word of other nodes. A checkpoint that came later may show that they have led us to a wrong branch, and
// blocks that lie deep are never replaced by themselves.
void Blockchain::followCheckpoints() {
  uint32_t good = 0;
  for (const auto& [height, hash] : m_checkpoints.points()) {
    if (height >= m_blocks.size()) {
      return;
    }
    if (m_store->blockHash(height) != hash) {
      logger(WARNING, BRIGHT_YELLOW) << "The block " << height << " is not the one from the checkpoints: the chain is taken off down to " << good
        << " and will come from the network again";
      rollbackBlockchainTo(good);
      return;
    }
    good = height;
  }
}

uint32_t Blockchain::blocksAboveCheckpoints() {
  const Lock lock(m_blockchain_lock);
  const uint32_t top = static_cast<uint32_t>(m_blocks.size()) - 1;
  const auto next = m_checkpoints.points().upper_bound(top);
  return top - (next == m_checkpoints.points().begin() ? 0 : std::prev(next)->first);
}

std::map<uint32_t, Crypto::Hash> Blockchain::makeCheckpoints() {
  const Lock lock(m_blockchain_lock);
  std::map<uint32_t, Crypto::Hash> points = m_checkpoints.points();
  const uint32_t last = points.empty() ? 0 : points.rbegin()->first;
  for (uint64_t height = (last / CHECKPOINT_STEP + 1) * uint64_t(CHECKPOINT_STEP); height + CHECKPOINT_DEPTH < m_blocks.size(); height += CHECKPOINT_STEP) {
    points.emplace(static_cast<uint32_t>(height), m_store->blockHash(static_cast<uint32_t>(height)));
  }
  return points;
}

// The blocks of an old daemon, or of this one after the folder "index" has been deleted: they are in the file, only the index has
// to be made. Can be interrupted at any time, the next start goes on.
void Blockchain::importBlocks() {
  if (m_store->blockCount() == 0 && m_store->fileSize() != 0) {
    m_store->startImport(m_store->fileSize());
  }
  const uint64_t end = m_store->importEnd();
  if (end == 0) {
    return;
  }

  logger(INFO, BRIGHT_WHITE) << "Making the index of " << end / 1000000 << " MB of blocks. It is done once and takes up to an hour.";
  const auto started = std::chrono::steady_clock::now();
  std::string buffer;
  uint64_t bufferStart = m_store->fileEnd();
  uint64_t offset = bufferStart;
  size_t portion = IMPORT_PORTION;
  while (offset < end) {
    BlockEntry block;
    size_t used = 0;
    try {
      block = Blocks::parse(std::string_view(buffer).substr(offset - bufferStart), &used);
    } catch (const std::exception& e) {
      // Most likely the end of the portion has come.
      if (bufferStart + buffer.size() >= end || portion > IMPORT_MAX_BLOCK) {
        logger(WARNING, BRIGHT_YELLOW) << "The last " << end - offset << " bytes of the file are not a block: " << e.what();
        break;
      }
      portion = bufferStart == offset && !buffer.empty() ? portion * 2 : IMPORT_PORTION;
      bufferStart = offset;
      buffer = m_store->readFile(offset, static_cast<size_t>(std::min<uint64_t>(portion, end - offset)));
      continue;
    }

    if (!importBlock(block, offset, static_cast<uint32_t>(used))) {
      break;
    }
    offset += used;
    m_store->commitIfTime();
    if (m_store->blockCount() % IMPORT_DISPLAY_STEP == 0) {
      logger(INFO, BLUE) << "Block " << m_store->blockCount() << ", " << offset * 100 / end << "%";
    }
  }
  m_store->finishImport();
  logger(INFO, BRIGHT_WHITE) << "The index is ready: " << m_store->blockCount() << " blocks in "
    << milliseconds(std::chrono::steady_clock::now() - started) / 1000 << " s";
}

bool Blockchain::importBlock(const BlockEntry& block, uint64_t offset, uint32_t bytes) {
  // A block that had been taken off by a reorganisation stays in the file. The one after it says so: its parent is earlier.
  const Crypto::Hash& parent = block.bl.previousBlockHash;
  if (m_store->blockCount() != 0 && parent != getTailId()) {
    const auto height = m_store->blockHeight(parent);
    if (!height) {
      logger(WARNING, BRIGHT_YELLOW) << "The file goes on with a block of another chain, stopping at " << m_store->blockCount();
      return false;
    }
    while (m_store->blockCount() > *height + 1) {
      removeLastBlock();
    }
  }

  const uint32_t height = m_store->blockCount();
  const auto damaged = [height](const char* what) {
    return std::runtime_error("The file with blocks is damaged at block " + std::to_string(height) + ": " + what);
  };
  if (block.height != height || block.transactions.size() != block.bl.transactionHashes.size() + 1) {
    throw damaged("wrong height or number of transactions");
  }
  for (uint16_t i = 0; i < block.transactions.size(); ++i) {
    const TransactionEntry& entry = block.transactions[i];
    const Crypto::Hash hash = getObjectHash(entry.tx);
    if (hash != (i == 0 ? getObjectHash(block.bl.baseTransaction) : block.bl.transactionHashes[i - 1])) {
      throw damaged("a transaction is not the one named in the block");
    }
    std::vector<uint32_t> indexes;
    if (!indexTransaction(entry.tx, hash, {height, i}, indexes) || indexes != entry.m_global_output_indexes) {
      throw damaged("a transaction does not fit the ones before it");
    }
  }
  m_store->adoptBlock(get_block_hash(block.bl), block.bl.timestamp, static_cast<uint32_t>(block.transactions.size()), offset, bytes);
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// ADDING BLOCKS
// --------------------------------------------------------------------------------------------------------------------

void Blockchain::prepareBlocks(std::vector<ParallelChecker::Work> blocks) {
  const Lock lock(m_blockchain_lock);

  // Under the checkpoints nobody looks at the proof and the signatures
  std::vector<ParallelChecker::Work> useful;
  uint32_t height = getCurrentBlockchainHeight();
  Crypto::Hash previous = getTailId();
  for (ParallelChecker::Work& work : blocks) {
    if (work.block.previousBlockHash != previous) {
      break;
    }
    previous = get_block_hash(work.block);
    if (!isInCheckpointZone(height++)) {
      useful.push_back(std::move(work));
    }
  }
  m_checks.prepare(useful, [this](const KeyInput& input) { return readRing(input); });
}

bool Blockchain::addNewBlock(const Block& block, block_verification_context& bvc) {
  Crypto::Hash hash;
  if (!get_block_hash(block, hash)) {
    logger(ERROR, BRIGHT_RED) << "Failed to get block hash, possible block has invalid format";
    bvc.m_verification_failed = true;
    return false;
  }

  bool isAdded = false;
  {
    // The pool first, otherwise two threads may wait for each other forever
    std::lock_guard<decltype(m_tx_pool)> poolLock(m_tx_pool);
    const Lock lock(m_blockchain_lock);

    if (haveBlock(hash)) {
      logger(TRACE) << "block with id = " << hash << " already exists";
      bvc.m_already_exists = true;
      return false;
    }

    if (block.previousBlockHash != getTailId()) {
      isAdded = addAlternativeBlock(block, hash, bvc);
    } else {
      isAdded = pushBlock(block, bvc);
      if (isAdded) {
        sendMessage(BlockchainMessage(NewBlockMessage(hash)));
      }
    }
  }

  if (isAdded && bvc.m_added_to_main_chain) {
    m_observerManager.notify(&IBlockchainStorageObserver::blockchainUpdated);
  }
  return isAdded;
}

bool Blockchain::pushBlock(const Block& block, block_verification_context& bvc) {
  std::vector<Transaction> transactions;
  if (!loadTransactions(block, transactions)) {
    bvc.m_verification_failed = true;
    return false;
  }
  if (!pushBlock(block, transactions, bvc)) {
    saveTransactions(transactions);
    return false;
  }
  return true;
}

bool Blockchain::pushBlock(const Block& block, const std::vector<Transaction>& transactions, block_verification_context& bvc) {
  const Lock lock(m_blockchain_lock);
  bool isAdded = false;
  try {
    isAdded = addBlock(block, transactions);
  } catch (const std::exception& e) {
    // Nobody knows what it is, but it must not stop the node: the chain stays as it was, the next block may be a good one
    logger(ERROR, BRIGHT_RED) << "The block at height " << m_blocks.size() << " cannot be checked and is refused: " << e.what();
  }
  if (!isAdded) {
    bvc.m_verification_failed = true;
    if (isOfOldRules(block)) {
      bvc.m_another_branch = bvc.m_another_rules = true;
    }
    return false;
  }

  m_store->commitIfTime();
  updateBlockSizeLimit();
  forgetOldBranches();
  bvc.m_verification_failed = false;
  bvc.m_added_to_main_chain = true;
  return true;
}

// False or an exception: nothing has changed
bool Blockchain::addBlock(const Block& block, const std::vector<Transaction>& transactions) {
  const auto started = std::chrono::steady_clock::now();
  const Crypto::Hash hash = get_block_hash(block);
  const uint32_t height = static_cast<uint32_t>(m_blocks.size());

  if (m_store->blockHeight(hash)) {
    logger(ERROR, BRIGHT_RED) << "Block " << hash << " already exists in blockchain.";
    return false;
  }
  if (!checkBlockVersion(block, hash) || !checkRootBlockSize(block, hash)) {
    return false;
  }
  if (block.previousBlockHash != getTailId()) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " has wrong previousBlockHash: " << block.previousBlockHash << ", expected: " << getTailId();
    return false;
  }
  if (!checkTimestamp(block)) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " has invalid timestamp: " << block.timestamp;
    return false;
  }

  const difficulty_type difficulty = getDifficultyForNextBlock();
  if (difficulty == 0) {
    logger(ERROR, BRIGHT_RED) << "!!!!!!!!! difficulty overhead !!!!!!!!!";
    return false;
  }

  const auto proofStarted = std::chrono::steady_clock::now();
  Crypto::Hash proof = NULL_HASH;
  if (isInCheckpointZone(height)) {
    if (!m_checkpoints.check_block(height, hash)) {
      logger(ERROR, BRIGHT_RED) << "CHECKPOINT VALIDATION FAILED";
      return false;
    }
  } else if (!m_checks.proof(block, proof) || !m_currency.checkProofOfWork(block, difficulty, proof)) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << ", has too weak proof of work: " << proof << ", expected difficulty: " << difficulty;
    return false;
  }
  const auto proofTime = std::chrono::steady_clock::now() - proofStarted;

  if (!checkMinerTransactionForm(block, height)) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " failed to pass prevalidation";
    return false;
  }

  // The transactions go into the index one by one: each has to see what the previous ones have spent.
  ChainStore::Together together(*m_store);
  BlockEntry entry;
  entry.bl = block;
  entry.height = height;
  entry.transactions.reserve(transactions.size() + 1);

  if (!pushTransaction(entry, block.baseTransaction, getObjectHash(block.baseTransaction))) {
    return false;
  }
  size_t size = getObjectBinarySize(block.baseTransaction);
  uint64_t fees = 0;
  uint64_t interest = 0;
  for (size_t i = 0; i < transactions.size(); ++i) {
    const Transaction& tx = transactions[i];
    const Crypto::Hash& txHash = block.transactionHashes[i];

    const char* fault = nullptr;
    if (block.majorVersion == BLOCK_MAJOR_VERSION_1 && tx.version > TRANSACTION_VERSION_1) {
      fault = "its version is not for this block";
    } else if (m_currency.forkedAt(height) && hasDuplicateRingMembers(tx)) {
      fault = "repeated ring members";
    } else if (!checkTransactionInputs(tx)) {
      fault = "wrong inputs";
    } else if (!checkTransactionOutputs(tx)) {
      fault = "wrong outputs";
    } else if (!pushTransaction(entry, tx, txHash)) {
      fault = "it does not fit the chain";
    }
    if (fault != nullptr) {
      logger(INFO, BRIGHT_WHITE) << "Block " << hash << " has at least one invalid transaction: " << txHash << ", " << fault;
      return false;
    }

    size += getObjectBinarySize(tx);
    fees += m_currency.getTransactionAllInputsAmount(tx) - getOutputAmount(tx);
    interest += m_currency.calculateTotalTransactionInterest(tx);
  }

  if (!checkCumulativeBlockSize(hash, size, height)) {
    return false;
  }

  const uint64_t generatedBefore = m_blocks.empty() ? 0 : m_blocks.back().already_generated_coins;
  const difficulty_type difficultyBefore = m_blocks.empty() ? 0 : m_blocks.back().cumulative_difficulty;
  uint64_t reward = 0;
  int64_t emissionChange = 0;
  if (!checkMinerReward(block, height, size, generatedBefore, fees, reward, emissionChange)) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " has invalid miner transaction";
    return false;
  }

  entry.block_cumulative_size = size;
  entry.cumulative_difficulty = difficultyBefore + difficulty;
  entry.already_generated_coins = generatedBefore + emissionChange + interest;
  m_blocks.push(hash, block.timestamp, entry);
  together.keep();

  logger(DEBUGGING) << "+++++ BLOCK SUCCESSFULLY ADDED\nid:\t" << hash << "\nPoW:\t" << proof << "\nHEIGHT " << height << ", difficulty:\t" << difficulty
    << "\nblock reward: " << m_currency.formatAmount(reward) << ", fee = " << m_currency.formatAmount(fees) << ", cumulative size: " << size << ", "
    << milliseconds(std::chrono::steady_clock::now() - started) << "(" << milliseconds(proofTime) << ")ms";
  return true;
}

// Adds the transaction to the block and to the index, or to neither
bool Blockchain::pushTransaction(BlockEntry& block, const Transaction& tx, const Crypto::Hash& hash) {
  const TransactionIndex position{block.height, static_cast<uint16_t>(block.transactions.size())};
  TransactionEntry entry{tx, {}};
  if (!indexTransaction(tx, hash, position, entry.m_global_output_indexes)) {
    return false;
  }
  block.transactions.push_back(std::move(entry));
  return true;
}

bool Blockchain::indexTransaction(const Transaction& tx, const Crypto::Hash& hash, TransactionIndex position, std::vector<uint32_t>& outputIndexes) {
  if (!m_store->addTransaction(hash, position)) {
    logger(ERROR, BRIGHT_RED) << "Duplicate transaction was pushed to blockchain.";
    return false;
  }

  const auto doubleSpending = [&] {
    logger(ERROR, BRIGHT_RED) << "Double spending transaction was pushed to blockchain.";
    m_store->removeTransaction(hash);
    return false;
  };
  if (!checkMultisignatureInputsDiff(tx)) {
    return doubleSpending();
  }
  for (size_t i = 0; i < tx.inputs.size(); ++i) {
    const auto* input = std::get_if<KeyInput>(&tx.inputs[i].base());
    if (input != nullptr && !m_store->addSpent(input->keyImage)) {
      while (i-- > 0) {
        if (const auto* added = std::get_if<KeyInput>(&tx.inputs[i].base())) {
          m_store->removeSpent(added->keyImage);
        }
      }
      return doubleSpending();
    }
  }
  for (const auto& input : tx.inputs) {
    if (const auto* spent = std::get_if<MultisignatureInput>(&input.base())) {
      m_store->useMultisignature(spent->amount, spent->outputIndex, true);
    }
  }

  outputIndexes.assign(tx.outputs.size(), 0);
  for (uint16_t i = 0; i < tx.outputs.size(); ++i) {
    const TransactionOutput& output = tx.outputs[i];
    if (std::holds_alternative<KeyOutput>(output.target.base())) {
      outputIndexes[i] = m_store->pushOutput(output.amount, {position, i});
    } else if (std::holds_alternative<MultisignatureOutput>(output.target.base())) {
      outputIndexes[i] = m_store->pushMultisignature(output.amount, {position, i});
    }
  }

  Crypto::Hash paymentId;
  if (BlockchainExplorerDataBuilder::getPaymentId(tx, paymentId)) {
    m_store->addPaymentId(paymentId, hash);
  }
  return true;
}

// The more there are the bigger the blocks may be
void Blockchain::updateBlockSizeLimit() {
  std::vector<size_t> sizes;
  if (!m_blocks.empty()) {
    getBackwardBlocksSize(m_blocks.size() - 1, sizes, m_currency.rewardBlocksWindow());
  }
  m_blockSizeLimit = 2 * std::max<size_t>(Common::medianValue(sizes), parameters::CRYPTONOTE_BLOCK_GRANTED_FULL_REWARD_ZONE);
}

// --------------------------------------------------------------------------------------------------------------------
// TAKING BLOCKS OFF
// --------------------------------------------------------------------------------------------------------------------

bool Blockchain::rollbackBlockchainTo(uint32_t height) {
  std::lock_guard<decltype(m_tx_pool)> poolLock(m_tx_pool);
  const Lock lock(m_blockchain_lock);
  if (height + 1 >= m_blocks.size()) {
    return false;
  }

  logger(INFO, BRIGHT_WHITE) << "Rolling back blockchain from " << m_blocks.size() - 1 << " to " << height;
  // They hang on the blocks that are about to disappear.
  m_alternativeBlocks.clear();
  m_alternativeByHeight.clear();

  const bool keepPayments = m_blocks.size() - 1 - height <= ROLLBACK_KEEPS_PAYMENTS;
  while (height + 1 < m_blocks.size()) {
    if (keepPayments) {
      popBlock();
    } else {
      removeLastBlock();
    }
    m_store->commitIfTime();
  }
  m_store->commit();
  updateBlockSizeLimit();
  logger(INFO, BRIGHT_WHITE) << "Rollback complete. Synchronization will resume.";
  return true;
}

// The transactions of the block return to the pool
void Blockchain::popBlock() {
  std::vector<Transaction> transactions;
  const BlockEntry& last = m_blocks.back();
  for (size_t i = 1; i < last.transactions.size(); ++i) {
    transactions.push_back(last.transactions[i].tx);
  }
  saveTransactions(transactions);
  removeLastBlock();
}

// The transactions of the block are forgotten
void Blockchain::removeLastBlock() {
  m_checks.forget();
  const BlockEntry& last = m_blocks.back();
  const uint64_t timestamp = last.bl.timestamp;
  ChainStore::Together together(*m_store);
  popTransactions(last);
  m_blocks.pop(timestamp);
  together.keep();
}

void Blockchain::popTransactions(const BlockEntry& block) {
  for (size_t i = block.transactions.size(); i-- > 1;) {
    popTransaction(block.transactions[i].tx, block.bl.transactionHashes[i - 1]);
  }
  if (!block.transactions.empty()) {
    popTransaction(block.bl.baseTransaction, getObjectHash(block.bl.baseTransaction));
  }
}

void Blockchain::popTransaction(const Transaction& tx, const Crypto::Hash& hash) {
  const auto broken = [this](const char* what) { logger(ERROR, BRIGHT_RED) << "Blockchain consistency broken - " << what; };

  const auto position = m_store->transaction(hash);
  if (!position) {
    broken("cannot find transaction by hash.");
    return;
  }

  for (size_t i = tx.outputs.size(); i-- > 0;) {
    const TransactionOutput& output = tx.outputs[i];
    const OutputPosition expected{*position, static_cast<uint16_t>(i)};
    if (std::holds_alternative<KeyOutput>(output.target.base())) {
      const uint32_t count = m_store->outputCount(output.amount);
      if (count == 0 || m_store->output(output.amount, count - 1) != expected) {
        broken("the last output of the amount is of another transaction.");
        continue;
      }
      m_store->popOutput(output.amount);
    } else if (std::holds_alternative<MultisignatureOutput>(output.target.base())) {
      const uint32_t count = m_store->multisignatureCount(output.amount);
      bool isUsed = false;
      if (count == 0 || m_store->multisignature(output.amount, count - 1, isUsed) != expected) {
        broken("the last multisignature output of the amount is of another transaction.");
        continue;
      }
      if (isUsed) {
        broken("attempting to remove used output.");
        continue;
      }
      m_store->popMultisignature(output.amount);
    }
  }

  for (const TransactionInput& input : tx.inputs) {
    if (const auto* key = std::get_if<KeyInput>(&input.base())) {
      if (!m_store->removeSpent(key->keyImage)) {
        broken("cannot find spent key.");
      }
    } else if (const auto* spent = std::get_if<MultisignatureInput>(&input.base())) {
      m_store->useMultisignature(spent->amount, spent->outputIndex, false);
    }
  }

  Crypto::Hash paymentId;
  if (BlockchainExplorerDataBuilder::getPaymentId(tx, paymentId)) {
    m_store->removePaymentId(paymentId, hash);
  }
  m_store->removeTransaction(hash);
}

// --------------------------------------------------------------------------------------------------------------------
// THE POOL AND THOSE WHO LISTEN
// --------------------------------------------------------------------------------------------------------------------

// Takes all the transactions of the block out of the pool, or none if some are missing
bool Blockchain::loadTransactions(const Block& block, std::vector<Transaction>& transactions) {
  transactions.clear();
  for (const Crypto::Hash& hash : block.transactionHashes) {
    Transaction tx;
    size_t size = 0;
    uint64_t fee = 0;
    if (!m_tx_pool.take_tx(hash, tx, size, fee)) {
      saveTransactions(transactions);
      return false;
    }
    transactions.push_back(std::move(tx));
  }
  return true;
}

void Blockchain::saveTransactions(const std::vector<Transaction>& transactions) {
  for (auto tx = transactions.rbegin(); tx != transactions.rend(); ++tx) {
    // After a crash the pool may be older than the chain and still have what is in the block
    tx_verification_context context{};
    if (!m_tx_pool.have_tx(getObjectHash(*tx)) && !m_tx_pool.add_tx(*tx, context, true)) {
      // The one who has paid sends it again. To stop here would leave the chain without the blocks that are being changed
      logger(ERROR, BRIGHT_RED) << "Failed to return the transaction " << getObjectHash(*tx) << " to the pool";
    }
  }
}

void Blockchain::sendMessage(const BlockchainMessage& message) {
  for (auto queue = m_messageQueueList.begin(); queue != m_messageQueueList.end(); ++queue) {
    queue->push(message);
  }
}

}
