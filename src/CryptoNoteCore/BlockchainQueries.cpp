// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//
// Answers about the chain: for the pool, the miner, wallets, explorers and other nodes. Nothing changes here.

#include "Blockchain.h"

#include <algorithm>
#include <limits>
#include <sstream>

#include "Common/ShuffleGenerator.h"
#include "Common/StringTools.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"
#include "CryptoNoteTools.h"
#include "Rpc/CoreRpcServerCommandsDefinitions.h"

using namespace Logging;

namespace CryptoNote {

// --------------------------------------------------------------------------------------------------------------------
// BLOCKS
// --------------------------------------------------------------------------------------------------------------------

uint32_t Blockchain::getCurrentBlockchainHeight() const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockCount();
}

Crypto::Hash Blockchain::getTailId() const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockCount() == 0 ? NULL_HASH : m_store->blockHash(m_store->blockCount() - 1);
}

Crypto::Hash Blockchain::getTailId(uint32_t& height) const {
  const Lock lock(m_blockchain_lock);
  assert(m_store->blockCount() != 0);
  height = m_store->blockCount() - 1;
  return getTailId();
}

Crypto::Hash Blockchain::getBlockIdByHeight(uint32_t height) const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockHash(height);
}

Crypto::Hash Blockchain::getPrevBlockHash() const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockCount() <= 1 ? NULL_HASH : getTailId();
}

std::vector<Crypto::Hash> Blockchain::getBlockIds(uint32_t startHeight, uint32_t maxCount) const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockHashes(startHeight, maxCount);
}

bool Blockchain::haveBlock(const Crypto::Hash& id) const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockHeight(id).has_value() || m_alternativeBlocks.count(id) != 0;
}

bool Blockchain::isBlockInMainChain(const Crypto::Hash& id) const {
  const Lock lock(m_blockchain_lock);
  return m_store->blockHeight(id).has_value();
}

bool Blockchain::getBlockByHash(const Crypto::Hash& hash, Block& block) {
  const Lock lock(m_blockchain_lock);
  if (const auto height = m_store->blockHeight(hash)) {
    block = m_blocks[*height].bl;
    return true;
  }
  const auto alternative = m_alternativeBlocks.find(hash);
  if (alternative == m_alternativeBlocks.end()) {
    return false;
  }
  block = alternative->second.bl;
  return true;
}

bool Blockchain::getBlockHeight(const Crypto::Hash& id, uint32_t& height) const {
  const Lock lock(m_blockchain_lock);
  const auto found = m_store->blockHeight(id);
  height = found.value_or(height);
  return found.has_value();
}

bool Blockchain::getBlocks(uint32_t start, uint32_t count, std::list<Block>& blocks, std::list<Transaction>& txs) {
  const Lock lock(m_blockchain_lock);
  if (start >= m_blocks.size()) {
    return false;
  }
  const uint64_t end = std::min<uint64_t>(m_blocks.size(), uint64_t(start) + count);
  m_blocks.load(start, end - start);
  for (uint64_t height = start; height < end; ++height) {
    const BlockEntry& entry = m_blocks[height];
    blocks.push_back(entry.bl);
    for (size_t i = 1; i < entry.transactions.size(); ++i) {
      txs.push_back(entry.transactions[i].tx);
    }
  }
  return true;
}

bool Blockchain::getBlocks(uint32_t start, uint32_t count, std::list<Block>& blocks) {
  const Lock lock(m_blockchain_lock);
  if (start >= m_blocks.size()) {
    return false;
  }
  const uint64_t end = std::min<uint64_t>(m_blocks.size(), uint64_t(start) + count);
  m_blocks.load(start, end - start);
  for (uint64_t height = start; height < end; ++height) {
    blocks.push_back(m_blocks[height].bl);
  }
  return true;
}

void Blockchain::visitBlocks(uint32_t start, uint32_t count, const BlockVisitor& visitor) {
  const Lock lock(m_blockchain_lock);
  const std::vector<Crypto::Hash> hashes = m_store->blockHashes(start, count);
  m_blocks.load(start, hashes.size());
  std::vector<const Transaction*> transactions;
  for (size_t i = 0; i < hashes.size(); ++i) {
    const BlockEntry& entry = m_blocks[start + i];
    transactions.clear();
    for (size_t j = 1; j < entry.transactions.size(); ++j) {
      transactions.push_back(&entry.transactions[j].tx);
    }
    if (!visitor(hashes[i], entry.bl, transactions, entry.block_cumulative_size)) {
      return;
    }
  }
}

uint64_t Blockchain::getBlockTimestamp(uint32_t height) {
  const Lock lock(m_blockchain_lock);
  return m_blocks[height].bl.timestamp;
}

bool Blockchain::getBlockSize(const Crypto::Hash& hash, size_t& size) {
  const Lock lock(m_blockchain_lock);
  if (const auto height = m_store->blockHeight(hash)) {
    size = m_blocks[*height].block_cumulative_size;
    return true;
  }
  const auto alternative = m_alternativeBlocks.find(hash);
  if (alternative == m_alternativeBlocks.end()) {
    return false;
  }
  size = alternative->second.block_cumulative_size;
  return true;
}

// Of so many blocks up to this one
bool Blockchain::getBackwardBlocksSize(size_t fromHeight, std::vector<size_t>& sizes, size_t count) {
  const Lock lock(m_blockchain_lock);
  if (fromHeight >= m_blocks.size()) {
    logger(ERROR, BRIGHT_RED) << "Sizes of blocks are asked from height " << fromHeight << ", but there are only " << m_blocks.size();
    return false;
  }
  for (size_t height = fromHeight + 1 - std::min(fromHeight + 1, count); height <= fromHeight; ++height) {
    sizes.push_back(m_blocks[height].block_cumulative_size);
  }
  return true;
}

bool Blockchain::getLowerBound(uint64_t timestamp, uint64_t startOffset, uint32_t& height) {
  const Lock lock(m_blockchain_lock);
  assert(startOffset < m_blocks.size());

  // The times of the blocks do not go strictly up, so the search begins with a reserve. A wallet made from a key asks from time 0
  const uint64_t wanted = timestamp - std::min(timestamp, m_currency.blockFutureTimeLimit());
  uint64_t from = startOffset;
  uint64_t to = m_blocks.size();
  while (from < to) {
    const uint64_t middle = from + (to - from) / 2;
    if (m_blocks[middle].bl.timestamp < wanted) {
      from = middle + 1;
    } else {
      to = middle;
    }
  }
  if (from == m_blocks.size()) {
    return false;
  }
  height = static_cast<uint32_t>(from);
  return true;
}

bool Blockchain::getBlockIdsByTimestamp(uint64_t timestampBegin, uint64_t timestampEnd, uint32_t limit, std::vector<Crypto::Hash>& hashes, uint32_t& count) const {
  const Lock lock(m_blockchain_lock);
  count = m_store->blocksByTime(timestampBegin, timestampEnd, limit, hashes);
  return count > 0 && limit > 0;
}

// --------------------------------------------------------------------------------------------------------------------
// DIFFICULTY AND COINS
// --------------------------------------------------------------------------------------------------------------------

difficulty_type Blockchain::getDifficultyForNextBlock() {
  const Lock lock(m_blockchain_lock);
  return difficultyInBranch({}, static_cast<uint32_t>(m_blocks.size()));
}

difficulty_type Blockchain::blockDifficulty(size_t height) {
  const Lock lock(m_blockchain_lock);
  if (height >= m_blocks.size()) {
    logger(ERROR, BRIGHT_RED) << "Difficulty of block " << height << " is asked, but there are only " << m_blocks.size();
    return 0;
  }
  const difficulty_type total = m_blocks[height].cumulative_difficulty;
  return height == 0 ? total : total - m_blocks[height - 1].cumulative_difficulty;
}

uint64_t Blockchain::getCoinsInCirculation() {
  const Lock lock(m_blockchain_lock);
  return m_blocks.empty() ? 0 : m_blocks.back().already_generated_coins;
}

uint64_t Blockchain::coinsEmittedAtHeight(uint64_t height) {
  const Lock lock(m_blockchain_lock);
  return m_blocks[height].already_generated_coins;
}

bool Blockchain::getAlreadyGeneratedCoins(const Crypto::Hash& hash, uint64_t& generatedCoins) {
  const Lock lock(m_blockchain_lock);
  if (const auto height = m_store->blockHeight(hash)) {
    generatedCoins = m_blocks[*height].already_generated_coins;
    return true;
  }
  const auto alternative = m_alternativeBlocks.find(hash);
  if (alternative == m_alternativeBlocks.end()) {
    return false;
  }
  generatedCoins = alternative->second.already_generated_coins;
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// TRANSACTIONS AND OUTPUTS
// --------------------------------------------------------------------------------------------------------------------

bool Blockchain::haveTransaction(const Crypto::Hash& id) const {
  const Lock lock(m_blockchain_lock);
  return m_store->transaction(id).has_value();
}

size_t Blockchain::getTotalTransactions() const {
  const Lock lock(m_blockchain_lock);
  return m_store->transactionCount();
}

bool Blockchain::getGeneratedTransactionsNumber(uint32_t height, uint64_t& generatedTransactions) const {
  const Lock lock(m_blockchain_lock);
  const auto count = m_store->transactionCountAt(height);
  generatedTransactions = count.value_or(0);
  return count.has_value();
}

bool Blockchain::getBlockContainingTransaction(const Crypto::Hash& txId, Crypto::Hash& blockId, uint32_t& blockHeight) const {
  const Lock lock(m_blockchain_lock);
  const auto position = m_store->transaction(txId);
  if (!position) {
    return false;
  }
  blockHeight = position->block;
  blockId = m_store->blockHash(blockHeight);
  return true;
}

bool Blockchain::getTransactionOutputGlobalIndexes(const Crypto::Hash& txId, std::vector<uint32_t>& indexes) {
  const Lock lock(m_blockchain_lock);
  const auto position = m_store->transaction(txId);
  if (!position) {
    logger(WARNING, YELLOW) << "warning: get_tx_outputs_gindexs failed to find transaction with id = " << txId;
    return false;
  }
  indexes = transactionAt(*position).m_global_output_indexes;
  return !indexes.empty();
}

bool Blockchain::getTransactionIdsByPaymentId(const Crypto::Hash& paymentId, std::vector<Crypto::Hash>& transactionHashes) const {
  const Lock lock(m_blockchain_lock);
  const auto found = m_store->transactionsByPaymentId(paymentId);
  transactionHashes.insert(transactionHashes.end(), found.begin(), found.end());
  return !found.empty();
}

bool Blockchain::getInputOutputs(const KeyInput& input, std::vector<std::pair<Crypto::Hash, size_t>>& outputs) {
  const Lock lock(m_blockchain_lock);
  for (const uint32_t index : relative_output_offsets_to_absolute(input.outputIndexes)) {
    const auto position = m_store->output(input.amount, index);
    if (!position) {
      logger(INFO) << "There is no output " << index << " of " << m_currency.formatAmount(input.amount);
      return false;
    }
    outputs.push_back({getObjectHash(transactionAt(position->transaction).tx), position->output});
  }
  return !input.outputIndexes.empty();
}

bool Blockchain::getMultisigOutputReference(const MultisignatureInput& input, std::pair<Crypto::Hash, size_t>& output) {
  const Lock lock(m_blockchain_lock);
  bool isUsed = false;
  const auto position = m_store->multisignature(input.amount, input.outputIndex, isUsed);
  if (!position) {
    logger(DEBUGGING) << "Transaction contains multisignature input with invalid amount or outputIndex.";
    return false;
  }
  output = {getObjectHash(transactionAt(position->transaction).tx), position->output};
  return true;
}

bool Blockchain::get_out_by_msig_gindex(uint64_t amount, uint64_t index, MultisignatureOutput& output) {
  const Lock lock(m_blockchain_lock);
  bool isUsed = false;
  const auto position = index > std::numeric_limits<uint32_t>::max() ? std::nullopt : m_store->multisignature(amount, static_cast<uint32_t>(index), isUsed);
  if (!position) {
    return false;
  }
  const auto* found = std::get_if<MultisignatureOutput>(&transactionAt(position->transaction).tx.outputs[position->output].target.base());
  if (found == nullptr) {
    return false;
  }
  output = *found;
  return true;
}

// A wallet hides its coin among these
bool Blockchain::getRandomOutsByAmount(const COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::request& req, COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::response& res) {
  const Lock lock(m_blockchain_lock);
  for (const uint64_t amount : req.amounts) {
    auto& result = res.outs.emplace_back();
    result.amount = amount;

    // The freshest are not given: a change of branches would spoil the transaction
    uint32_t count = m_store->outputCount(amount);
    const auto isFresh = [&](uint32_t block) { return block + m_currency.minedMoneyUnlockWindowAt(block) > m_store->blockCount(); };
    while (count > 0 && isFresh(m_store->output(amount, count - 1)->transaction.block)) {
      --count;
    }
    if (count == 0) {
      logger(DEBUGGING) << "No outputs of " << m_currency.formatAmount(amount) << " to choose from";
      continue;
    }

    ShuffleGenerator<uint32_t, Crypto::random_engine<uint32_t>> generator(count);
    for (uint32_t i = 0; i < count && result.outs.size() < req.outs_count; ++i) {
      const uint32_t index = generator();
      const OutputPosition position = m_store->output(amount, index).value();
      const Transaction& tx = transactionAt(position.transaction).tx;
      const auto* output = std::get_if<KeyOutput>(&tx.outputs.at(position.output).target.base());
      if (output != nullptr && isUnlocked(tx.unlockTime)) {
        COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::out_entry entry;
        entry.global_amount_index = index;
        entry.out_key = output->key;
        result.outs.push_back(entry);
      }
    }
  }
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// OTHER BRANCHES
// --------------------------------------------------------------------------------------------------------------------

bool Blockchain::getAlternativeBlocks(std::list<Block>& blocks) const {
  const Lock lock(m_blockchain_lock);
  for (const auto& [hash, entry] : m_alternativeBlocks) {
    blocks.push_back(entry.bl);
  }
  return true;
}

uint32_t Blockchain::getAlternativeBlocksCount() const {
  const Lock lock(m_blockchain_lock);
  return static_cast<uint32_t>(m_alternativeBlocks.size());
}

bool Blockchain::getOrphanBlockIdsByHeight(uint32_t height, std::vector<Crypto::Hash>& blockHashes) {
  const Lock lock(m_blockchain_lock);
  return m_alternativeByHeight.find(height, blockHashes);
}

// --------------------------------------------------------------------------------------------------------------------
// OTHER NODES
// --------------------------------------------------------------------------------------------------------------------

std::vector<Crypto::Hash> Blockchain::buildSparseChain() const {
  const Lock lock(m_blockchain_lock);
  return buildSparseChain(getTailId());
}

std::vector<Crypto::Hash> Blockchain::buildSparseChain(const Crypto::Hash& startBlockId) const {
  const Lock lock(m_blockchain_lock);
  std::vector<Crypto::Hash> branch;
  Crypto::Hash block = startBlockId;
  for (auto it = m_alternativeBlocks.find(block); it != m_alternativeBlocks.end(); it = m_alternativeBlocks.find(block)) {
    branch.push_back(block);
    block = it->second.bl.previousBlockHash;
  }

  std::vector<Crypto::Hash> chain;
  for (size_t i = 1; i <= branch.size(); i *= 2) {
    chain.push_back(branch[i - 1]);
  }
  const uint64_t count = uint64_t(m_store->blockHeight(block).value()) + 1;
  for (uint64_t i = 1; i <= count; i *= 2) {
    chain.push_back(m_store->blockHash(static_cast<uint32_t>(count - i)));
  }
  const Crypto::Hash first = m_store->blockHash(0);
  if (chain.back() != first) {
    chain.push_back(first);
  }
  return chain;
}

uint32_t Blockchain::findBlockchainSupplement(const std::vector<Crypto::Hash>& ids) const {
  const Lock lock(m_blockchain_lock);
  for (const Crypto::Hash& id : ids) {
    if (const auto height = m_store->blockHeight(id)) {
      return *height;
    }
  }
  return 0;
}

std::vector<Crypto::Hash> Blockchain::findBlockchainSupplement(const std::vector<Crypto::Hash>& remoteBlockIds, size_t maxCount, uint32_t& totalBlockCount,
    uint32_t& startBlockIndex) const {
  const Lock lock(m_blockchain_lock);
  totalBlockCount = getCurrentBlockchainHeight();
  startBlockIndex = findBlockchainSupplement(remoteBlockIds);
  return m_store->blockHashes(startBlockIndex, static_cast<uint32_t>(maxCount));
}

bool Blockchain::handleGetObjects(NOTIFY_REQUEST_GET_OBJECTS::request& arg, NOTIFY_RESPONSE_GET_OBJECTS::request& rsp) {
  const Lock lock(m_blockchain_lock);
  rsp.current_blockchain_height = getCurrentBlockchainHeight();
  // A node that catches up asks for blocks in a row
  const auto first = arg.blocks.empty() ? std::nullopt : m_store->blockHeight(arg.blocks.front());
  const auto last = arg.blocks.empty() ? std::nullopt : m_store->blockHeight(arg.blocks.back());
  if (first && last && *last >= *first && *last - *first < arg.blocks.size()) {
    m_blocks.load(*first, *last - *first + 1);
  }
  for (const Crypto::Hash& id : arg.blocks) {
    const auto height = m_store->blockHeight(id);
    if (!height) {
      rsp.missed_ids.push_back(id);
      continue;
    }
    const BlockEntry& source = m_blocks[*height];
    block_complete_entry& entry = rsp.blocks.emplace_back();
    entry.block = Common::asString(toBinaryArray(source.bl));
    for (size_t i = 1; i < source.transactions.size(); ++i) {
      entry.txs.push_back(Common::asString(toBinaryArray(source.transactions[i].tx)));
    }
  }

  std::list<Transaction> txs;
  getTransactions(arg.txs, txs, rsp.missed_ids);
  for (const Transaction& tx : txs) {
    rsp.txs.push_back(Common::asString(toBinaryArray(tx)));
  }
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// THE CONSOLE
// --------------------------------------------------------------------------------------------------------------------

void Blockchain::print_blockchain(uint64_t start, uint64_t end) {
  const Lock lock(m_blockchain_lock);
  if (start >= m_blocks.size()) {
    logger(INFO, BRIGHT_WHITE) << "Wrong starter index set: " << start << ", expected max index " << m_blocks.size() - 1;
    return;
  }
  std::stringstream text;
  for (uint64_t height = start; height < std::min(end, m_blocks.size()); ++height) {
    const BlockEntry block = m_blocks[height];
    text << "height " << height << ", timestamp " << block.bl.timestamp << ", cumul_dif " << block.cumulative_difficulty << ", cumul_size "
      << block.block_cumulative_size << "\nid\t\t" << m_store->blockHash(static_cast<uint32_t>(height)) << "\ndifficulty\t\t" << blockDifficulty(height)
      << ", nonce " << block.bl.nonce << ", tx_count " << block.bl.transactionHashes.size() << '\n';
  }
  logger(INFO, BRIGHT_WHITE) << "Current blockchain:\n" << text.str();
}

void Blockchain::print_blockchain_index() {
  const Lock lock(m_blockchain_lock);
  logger(INFO, BRIGHT_WHITE) << "Current blockchain index:";
  for (uint32_t height = 0; height < m_store->blockCount(); ++height) {
    logger(INFO, BRIGHT_WHITE) << "id\t\t" << m_store->blockHash(height) << " height" << height;
  }
}

void Blockchain::print_blockchain_outs(const std::string& file) {
  const Lock lock(m_blockchain_lock);
  std::stringstream text;
  for (const uint64_t amount : m_store->outputAmounts()) {
    text << "amount: " << amount << '\n';
    for (uint32_t i = 0; i != m_store->outputCount(amount); ++i) {
      const OutputPosition position = m_store->output(amount, i).value();
      text << "\t" << getObjectHash(transactionAt(position.transaction).tx) << ": " << position.output << '\n';
    }
  }
  if (Common::saveStringToFile(file, text.str())) {
    logger(INFO, BRIGHT_WHITE) << "Current outputs index writen to file: " << file;
  } else {
    logger(WARNING, BRIGHT_YELLOW) << "Failed to write current outputs index to file: " << file;
  }
}

}
