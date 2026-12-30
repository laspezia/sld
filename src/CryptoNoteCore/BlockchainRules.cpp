// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//
// Whether a block and its transactions are good. All the nodes have to answer the same, and the blocks of the past have to stay good:
// a rule changes only from a height all the owners of nodes know in advance.

#include "Blockchain.h"

#include <algorithm>
#include <ctime>

#include "Common/Math.h"
#include "CryptoNoteConfig.h"
#include "CryptoNoteTools.h"

using namespace Logging;

namespace CryptoNote {

namespace {

// Below it key images were not checked to be of the main subgroup
constexpr uint32_t KEY_IMAGE_CHECK_HEIGHT = 385000;

}

// --------------------------------------------------------------------------------------------------------------------
// THE BLOCK
// --------------------------------------------------------------------------------------------------------------------

uint8_t Blockchain::for_height_get_block_major_version(uint64_t height) const {
#ifdef LEGACY_CODEBASE
  if (m_currency.forkedAt(height)) {
    return BLOCK_MAJOR_VERSION_5;
  }
  if (height > Z_FORK_BLOCK_3) {
    return BLOCK_MAJOR_VERSION_4;
  }
  if (height > Z_FORK_BLOCK_2) {
    return BLOCK_MAJOR_VERSION_3;
  }
  if (height > Z_FORK_BLOCK_1) {
    return BLOCK_MAJOR_VERSION_2;
  }
  return BLOCK_MAJOR_VERSION_1;
#endif
#ifdef PASSATELLI
  return BLOCK_MAJOR_VERSION_7;
#endif
}

bool Blockchain::checkBlockVersion(const Block& block, const Crypto::Hash& hash) const {
  const uint64_t height = get_block_height(block);
  const uint8_t expected = for_height_get_block_major_version(height);
  if (block.majorVersion != expected) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " has wrong major version: " << int(block.majorVersion) << ", at height " << height
      << " expected version is " << int(expected);
    return false;
  }
  return true;
}

bool Blockchain::isOfOldRules(const Block& block) const {
  return block.majorVersion == BLOCK_MAJOR_VERSION_4 && for_height_get_block_major_version(get_block_height(block)) == BLOCK_MAJOR_VERSION_5;
}

bool Blockchain::checkRootBlockSize(const Block& block, const Crypto::Hash& hash) const {
  if (block.majorVersion < BLOCK_MAJOR_VERSION_3) {
    return true;
  }
  auto serializer = makeRootBlockSerializer(block, false, false);
  size_t size = 0;
  if (!getObjectBinarySize(serializer, size)) {
    logger(ERROR, BRIGHT_RED) << "Block " << hash << ": failed to determine root block size";
    return false;
  }
  if (size > MAX_ROOT_BLOCK_SIZE_Z) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " contains too big root block: " << size << " bytes, expected no more than "
      << MAX_ROOT_BLOCK_SIZE_Z << " bytes";
    return false;
  }
  return true;
}

bool Blockchain::checkCumulativeBlockSize(const Crypto::Hash& hash, size_t size, uint64_t height) const {
  const size_t limit = m_currency.maxBlockCumulativeSize(height);
  if (size > limit) {
    logger(INFO, BRIGHT_WHITE) << "Block " << hash << " is too big: " << size << " bytes, expected no more than " << limit << " bytes";
    return false;
  }
  return true;
}

bool Blockchain::checkTimestamp(const Block& block) {
  const uint64_t limit = get_block_height(block) >= Z_FORK_BLOCK_5 ? TIMESTAMP_HACK_1_FUTURE_TIME_LIMIT_Z : m_currency.blockFutureTimeLimit();
  if (block.timestamp > static_cast<uint64_t>(std::time(nullptr)) + limit) {
    logger(INFO, BRIGHT_WHITE) << "Timestamp of block with id: " << get_block_hash(block) << ", " << block.timestamp
      << ", is further in the future than " << limit << " s.";
    return false;
  }

  std::vector<uint64_t> previous;
  const uint64_t count = std::min<uint64_t>(m_blocks.size(), m_currency.timestampCheckWindow());
  for (uint64_t height = m_blocks.size() - count; height != m_blocks.size(); ++height) {
    previous.push_back(m_blocks[height].bl.timestamp);
  }
  return checkTimestamp(std::move(previous), block);
}

// Not earlier than the middle one of the previous blocks
bool Blockchain::checkTimestamp(std::vector<uint64_t> previous, const Block& block) const {
  if (previous.size() < m_currency.timestampCheckWindow()) {
    return true;
  }
  const uint64_t median = Common::medianValue(previous);
  if (block.timestamp < median) {
    logger(INFO, BRIGHT_WHITE) << "Timestamp of block with id: " << get_block_hash(block) << ", " << block.timestamp << ", less than median of last "
      << m_currency.timestampCheckWindow() << " blocks, " << median;
    return false;
  }
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// THE REWARD
// --------------------------------------------------------------------------------------------------------------------

bool Blockchain::checkMinerTransactionForm(const Block& block, uint32_t height) const {
  const Transaction& tx = block.baseTransaction;
  const auto wrong = [this](const std::string& what) {
    logger(ERROR, BRIGHT_RED) << "The miner's transaction is wrong: " << what;
    return false;
  };

  const auto* input = tx.inputs.size() == 1 ? std::get_if<BaseInput>(&tx.inputs[0].base()) : nullptr;
  if (input == nullptr) {
    return wrong("it should have one input of its own type");
  }
  // Other coins have none here. This one comes from a coin with deposits, whose transactions keep signatures differently.
  if (tx.signatures.size() > 1) {
    return wrong("it has " + std::to_string(tx.signatures.size()) + " signatures");
  }
  if (input->blockIndex != height) {
    return wrong("its height is " + std::to_string(input->blockIndex) + ", not " + std::to_string(height));
  }

  uint64_t unlockTime = height + m_currency.minedMoneyUnlockWindowAt(height);
  if (m_currency.forkedAt(height)) {
    // the first blocks of a test chain are not special any more
  } else if (height < parameters::INITIAL_BLOCKS_TO_SKIP_Z) {
    unlockTime = height + 1;
  } else if (height < parameters::INITIAL_BLOCKS_TO_SKIP_Z + parameters::RUSH_BLOCKS_Z) {
    unlockTime = height + parameters::RUSH_REWARD_LOCK_Z;
  }
  if (tx.unlockTime != unlockTime) {
    return wrong("its unlock time is " + std::to_string(tx.unlockTime) + ", not " + std::to_string(unlockTime));
  }

  if (!check_outs_valid(tx)) {
    return wrong("invalid outputs");
  }
  if (!check_outs_overflow(tx)) {
    return wrong("the sum of the outputs is too big");
  }
  return true;
}

bool Blockchain::checkMinerReward(const Block& block, uint32_t height, size_t size, uint64_t generatedCoins, uint64_t fee, uint64_t& reward, int64_t& emissionChange) {
  std::vector<size_t> sizes;
  if (!m_blocks.empty()) {
    getBackwardBlocksSize(m_blocks.size() - 1, sizes, m_currency.rewardBlocksWindow());
  }
  const Crypto::Hash previous = getPrevBlockHash();
  if (!m_currency.getBlockReward(Common::medianValue(sizes), size, generatedCoins, fee, height, reward, emissionChange, previous)) {
    logger(INFO, BRIGHT_WHITE) << "block size " << size << " is bigger than allowed for this blockchain";
    return false;
  }

  if (previous == NULL_HASH) {
    return true;  // the very first blocks
  }

  const uint64_t taken = getOutputAmount(block.baseTransaction);
  if (!m_currency.isMinerRewardValid(taken, reward, fee, height)) {
    logger(ERROR, BRIGHT_RED) << "Coinbase transaction at height " << height << " takes " << m_currency.formatAmount(taken) << ", block reward is "
      << m_currency.formatAmount(reward) << ", fee is " << m_currency.formatAmount(fee);
    return false;
  }
  if (taken != reward) {
    // Accepted only because the strict rules have not started yet. The line is what a replay of the chain looks for.
    logger(WARNING, BRIGHT_YELLOW) << "INEXACT REWARD at height " << height << ": taken " << m_currency.formatAmount(taken) << ", due "
      << m_currency.formatAmount(reward) << ", fee " << m_currency.formatAmount(fee);
  }
  return true;
}

// --------------------------------------------------------------------------------------------------------------------
// TRANSACTIONS
// --------------------------------------------------------------------------------------------------------------------

bool Blockchain::haveSpentInputs(const Transaction& tx) {
  const Lock lock(m_blockchain_lock);
  return std::any_of(tx.inputs.begin(), tx.inputs.end(), [this](const TransactionInput& input) {
    if (const auto* key = std::get_if<KeyInput>(&input.base())) {
      return m_store->isSpent(key->keyImage);
    }
    const auto* multisignature = std::get_if<MultisignatureInput>(&input.base());
    bool isUsed = false;
    return multisignature != nullptr && m_store->multisignature(multisignature->amount, multisignature->outputIndex, isUsed) && isUsed;
  });
}

bool Blockchain::checkTransactionSize(size_t blobSize) {
  const uint64_t limit = m_blockSizeLimit - m_currency.minerTxBlobReservedSize();
  if (blobSize >= limit) {
    logger(ERROR) << "transaction is too big " << blobSize << ", maximum allowed size is " << limit;
    return false;
  }
  return true;
}

bool Blockchain::checkTransactionInputs(const Transaction& tx, BlockInfo& maxUsedBlock) {
  return checkTransactionInputs(tx, maxUsedBlock, static_cast<BlockInfo*>(nullptr)) && checkTransactionOutputs(tx);
}

// The pool asks about the same transaction again and again, and checking signatures is long. Once right, they stay right as long as the block with
// the freshest of the outputs is in the chain and the chain is not shorter than it was: in a shorter one the coins may be too young again.
// Once wrong, they stay wrong as long as the last block is the same.
bool Blockchain::checkTransactionInputs(const Transaction& tx, BlockInfo& maxUsedBlock, BlockInfo& lastFailed) {
  const Lock lock(m_blockchain_lock);
  const uint32_t blocks = getCurrentBlockchainHeight();
  if (!maxUsedBlock.empty() && maxUsedBlock.checkedAt <= blocks && maxUsedBlock.height < blocks && getBlockIdByHeight(maxUsedBlock.height) == maxUsedBlock.id) {
    return true;
  }
  if (!lastFailed.empty() && lastFailed.id == getTailId()) {
    return false;
  }

  BlockInfo tail;
  if (!checkTransactionInputs(tx, maxUsedBlock, &tail)) {
    lastFailed = tail;
    return false;
  }
  return true;
}

bool Blockchain::checkTransactionInputs(const Transaction& tx, BlockInfo& maxUsedBlock, BlockInfo* tail) {
  const Lock lock(m_blockchain_lock);
  if (tail != nullptr) {
    tail->id = getTailId(tail->height);
  }
  if (!checkTransactionInputs(tx, &maxUsedBlock.height)) {
    return false;
  }
  maxUsedBlock.id = getBlockIdByHeight(maxUsedBlock.height);
  maxUsedBlock.checkedAt = getCurrentBlockchainHeight();
  return true;
}

bool Blockchain::checkTransactionInputs(const Transaction& tx, uint32_t* maxUsedHeight) {
  if (maxUsedHeight != nullptr) {
    *maxUsedHeight = 0;
  }
  if (tx.signatures.size() < tx.inputs.size()) {
    return false;
  }

  const Crypto::Hash prefixHash = getObjectHash(static_cast<const TransactionPrefix&>(tx));
  const uint32_t height = getCurrentBlockchainHeight();
  const bool isTrusted = isInCheckpointZone(height) || m_currency.isKnownForgery(height, tx);
  // The work ahead grows only while everything is right: a thousand forged signatures must not cost much more than one.
  size_t portion = 1;
  size_t prepared = 0;
  for (size_t i = 0; i < tx.inputs.size(); ++i) {
    if (const auto* key = std::get_if<KeyInput>(&tx.inputs[i].base())) {
      if (key->outputIndexes.empty()) {
        logger(ERROR, BRIGHT_RED) << "empty in_to_key.outputIndexes in transaction with id " << getObjectHash(tx);
        return false;
      }
      if (m_store->isSpent(key->keyImage)) {
        logger(DEBUGGING) << "Key image already spent in blockchain: " << Common::podToHex(key->keyImage);
        return false;
      }
      if (!isTrusted && i >= prepared) {
        m_checks.prepare(tx, i, portion, [this](const KeyInput& input) { return readRing(input); });
        prepared = i + portion;
        portion *= 2;
      }
      if (!isTrusted && !checkKeyInput(tx, prefixHash, i, maxUsedHeight)) {
        logger(INFO, BRIGHT_RED) << "Failed to check ring signature for tx " << getObjectHash(tx);
        return false;
      }
    } else if (std::holds_alternative<MultisignatureInput>(tx.inputs[i].base())) {
      if (!checkMultisignatureInput(tx, prefixHash, i, maxUsedHeight)) {
        return false;
      }
    } else {
      logger(INFO, BRIGHT_WHITE) << "Transaction " << getObjectHash(tx) << " contains input of unsupported type.";
      return false;
    }
  }
  return true;
}

bool Blockchain::checkKeyInput(const Transaction& tx, const Crypto::Hash& prefixHash, size_t number, uint32_t* maxUsedHeight) {
  const auto check = m_checks.ring(tx, prefixHash, number, [this](const KeyInput& input) { return readRing(input); });
  if (!check) {
    logger(INFO) << "There are no such outputs of " << m_currency.formatAmount(std::get<KeyInput>(tx.inputs[number]).amount) << " as the input names";
    return false;
  }

  for (const uint64_t unlockTime : check->unlockTimes) {
    if (!isUnlocked(unlockTime)) {
      logger(INFO) << "One of the outputs named in the input is still locked, its unlock time is " << unlockTime;
      return false;
    }
  }
  if (maxUsedHeight != nullptr) {
    *maxUsedHeight = std::max(*maxUsedHeight, check->lastHeight);
  }
  return check->isSignatureRight && (check->isImageProper || m_blocks.size() <= KEY_IMAGE_CHECK_HEIGHT);
}

// Is called from several threads at once, so it goes past m_blocks. Nothing if there are no such outputs or they are of another type.
std::optional<Ring> Blockchain::readRing(const KeyInput& input) const {
  if (input.outputIndexes.empty()) {
    return std::nullopt;
  }

  Ring ring;
  for (const uint32_t index : relative_output_offsets_to_absolute(input.outputIndexes)) {
    const auto position = m_store->output(input.amount, index);
    // An output of the very block that is being added has its number already, but it cannot be spent yet
    if (!position || position->transaction.block >= m_store->blockCount()) {
      return std::nullopt;
    }

    const BlockEntry block = Blocks::parse(m_store->blockData(position->transaction.block));
    const Transaction& tx = block.transactions.at(position->transaction.transaction).tx;
    const auto* output = std::get_if<KeyOutput>(&tx.outputs.at(position->output).target.base());
    if (output == nullptr) {
      return std::nullopt;
    }
    ring.keys.push_back(output->key);
    ring.unlockTimes.push_back(tx.unlockTime);
    ring.lastHeight = std::max(ring.lastHeight, position->transaction.block);
  }
  return ring;
}

bool Blockchain::checkMultisignatureInput(const Transaction& tx, const Crypto::Hash& prefixHash, size_t number, uint32_t* maxUsedHeight) {
  const MultisignatureInput& input = std::get<MultisignatureInput>(tx.inputs[number]);
  const std::vector<Crypto::Signature>& signatures = tx.signatures[number];
  const auto wrong = [&](const char* what) {
    logger(DEBUGGING) << "Transaction " << getObjectHash(tx) << " has a wrong multisignature input: " << what;
    return false;
  };

  bool isUsed = false;
  const auto position = m_store->multisignature(input.amount, input.outputIndex, isUsed);
  if (!position || position->transaction.block >= m_store->blockCount()) {
    return wrong("there is no such output");
  }
  if (isUsed) {
    return wrong("the output has been spent");
  }

  const Transaction& source = transactionAt(position->transaction).tx;
  if (!isUnlocked(source.unlockTime)) {
    return wrong("the output is locked");
  }
  const auto* output = std::get_if<MultisignatureOutput>(&source.outputs.at(position->output).target.base());
  if (output == nullptr) {
    return wrong("the output is of another type");
  }
  if (input.signatureCount != output->requiredSignatureCount || input.signatureCount != signatures.size()) {
    return wrong("the number of signatures");
  }
  if (input.term != output->term) {
    return wrong("the term");
  }
  if (output->term != 0 && position->transaction.block + output->term > getCurrentBlockchainHeight()) {
    return wrong("the deposit has not ended");
  }

  if (maxUsedHeight != nullptr) {
    *maxUsedHeight = std::max(*maxUsedHeight, position->transaction.block);
  }

  // The signatures go in the order of the keys, some keys may have none
  size_t right = 0;
  for (size_t i = 0; i < output->keys.size() && right < signatures.size(); ++i) {
    if (Crypto::check_signature(prefixHash, output->keys[i], signatures[right])) {
      ++right;
    }
  }
  return right == signatures.size() || wrong("the signatures");
}

bool Blockchain::checkTransactionOutputs(const Transaction& tx) const {
  for (const TransactionOutput& output : tx.outputs) {
    const auto* multisignature = std::get_if<MultisignatureOutput>(&output.target.base());
    if (multisignature == nullptr) {
      continue;
    }

    const char* fault = nullptr;
    if (tx.version < TRANSACTION_VERSION_2) {
      fault = "the transaction is of an old version";
    } else if (multisignature->term != 0) {
      if (multisignature->term < m_currency.depositMinTerm() || multisignature->term > m_currency.depositMaxTerm()) {
        fault = "the term";
      } else if (output.amount < m_currency.depositMinAmount()) {
        fault = "the amount is too small for a deposit";
      }
    }
    if (fault != nullptr) {
      logger(INFO, BRIGHT_WHITE) << getObjectHash(tx) << " has a wrong multisignature output: " << fault;
      return false;
    }
  }
  return true;
}

// A small number is a height, a big one is a time
bool Blockchain::isUnlocked(uint64_t unlockTime) const {
  if (unlockTime < m_currency.maxBlockHeight()) {
    return getCurrentBlockchainHeight() - 1 + m_currency.lockedTxAllowedDeltaBlocks() >= unlockTime;
  }
  return static_cast<uint64_t>(std::time(nullptr)) + m_currency.lockedTxAllowedDeltaSeconds() >= unlockTime;
}

}
