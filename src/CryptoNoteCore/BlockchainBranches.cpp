// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//
// Sometimes two miners find a block at the same height, and for a while there are two branches. The one with more work behind it wins:
// the blocks of the other are taken off, their payments return to the pool.

#include "Blockchain.h"

#include <algorithm>

#include "CryptoNoteConfig.h"
#include "CryptoNoteTools.h"

using namespace Logging;

namespace CryptoNote {

namespace {

// The blocks of dead branches are shown by explorers, so they are kept longer than they may be needed.
constexpr uint32_t DEAD_BRANCHES_KEPT = 1000;

}

bool Blockchain::addAlternativeBlock(const Block& block, const Crypto::Hash& hash, block_verification_context& bvc, bool sendNewAlternativeBlockMessage) {
  const auto refuse = [&](const std::string& why) {
    logger(INFO, BRIGHT_RED) << "Alternative block " << hash << " is refused: " << why;
    bvc.m_verification_failed = true;
    return false;
  };

  const uint32_t declaredHeight = get_block_height(block);
  if (declaredHeight == 0) {
    return refuse("wrong miner transaction");
  }
  if (isOfOldRules(block)) {
    bvc.m_another_branch = bvc.m_another_rules = true;
    return refuse("it is made by the rules before the fork");
  }
  if (!m_checkpoints.is_alternative_block_allowed(getCurrentBlockchainHeight(), declaredHeight,
      m_currency.minedMoneyUnlockWindowAt(getCurrentBlockchainHeight()))) {
    bvc.m_another_branch = true;
    return refuse("too late, it is at height " + std::to_string(declaredHeight) + " and we have " + std::to_string(getCurrentBlockchainHeight()) + " blocks");
  }
  if (!checkBlockVersion(block, hash) || !checkRootBlockSize(block, hash)) {
    return refuse("version or size");
  }

  // Some transactions may be unknown, then the size is not exact. It will be checked again if the branch wins.
  std::vector<Transaction> transactions;
  std::vector<Crypto::Hash> unknown;
  getTransactions(block.transactionHashes, transactions, unknown, true);
  size_t size = getObjectBinarySize(block.baseTransaction);
  for (const Transaction& tx : transactions) {
    size += getObjectBinarySize(tx);
  }
  if (!checkCumulativeBlockSize(hash, size, declaredHeight)) {
    return refuse("size");
  }

  // The branch from this block down to the main chain
  Branch branch;
  std::vector<uint64_t> timestamps;
  Crypto::Hash parent = block.previousBlockHash;
  for (auto it = m_alternativeBlocks.find(parent); it != m_alternativeBlocks.end(); it = m_alternativeBlocks.find(parent)) {
    branch.push_back({it->first, &it->second});
    timestamps.push_back(it->second.bl.timestamp);
    parent = it->second.bl.previousBlockHash;
  }
  std::reverse(branch.begin(), branch.end());
  const auto root = m_store->blockHeight(parent);
  if (!root) {
    bvc.m_marked_as_orphaned = true;
    logger(INFO, CYAN) << "Alternative block " << hash << " is rejected since lost the parent";
    return true;
  }

  // The very first block is not counted
  for (uint32_t height = *root; height > 0 && timestamps.size() < m_currency.timestampCheckWindow(); --height) {
    timestamps.push_back(m_blocks[height].bl.timestamp);
  }
  if (!checkTimestamp(timestamps, block)) {
    return refuse("timestamp");
  }

  BlockEntry entry;
  entry.bl = block;
  entry.height = *root + static_cast<uint32_t>(branch.size()) + 1;
  entry.block_cumulative_size = size;

  bool isCheckpoint = false;
  if (!m_checkpoints.check_block(entry.height, hash, isCheckpoint)) {
    return refuse("CHECKPOINT VALIDATION FAILED");
  }

  const difficulty_type difficulty = difficultyInBranch(branch, entry.height);
  if (difficulty == 0) {
    return refuse("!!!!!!! DIFFICULTY OVERHEAD !!!!!!!");
  }
  Crypto::Hash proof = NULL_HASH;
  if (!m_checks.proof(block, proof) || !m_currency.checkProofOfWork(block, difficulty, proof)) {
    return refuse("not enough proof of work, " + Common::podToHex(proof) + " for difficulty " + std::to_string(difficulty));
  }
  if (!checkMinerTransactionForm(block, entry.height)) {
    return refuse("wrong miner transaction");
  }
  entry.cumulative_difficulty = difficulty + (branch.empty() ? m_blocks[*root].cumulative_difficulty : branch.back().entry->cumulative_difficulty);

  const auto [place, isNew] = m_alternativeBlocks.emplace(hash, std::move(entry));
  if (!isNew) {
    logger(ERROR, BRIGHT_RED) << "insertion of new alternative block returned as it already exist";
    return false;
  }
  m_alternativeByHeight.add(block);
  branch.push_back({hash, &place->second});

  const difficulty_type ours = m_blocks.back().cumulative_difficulty;
  const difficulty_type theirs = place->second.cumulative_difficulty;
  if (isCheckpoint || ours < theirs) {
    logger(INFO, BRIGHT_CYAN) << "START REORGANIZE on height: " << *root + 1 << " of " << m_blocks.size() - 1 << ", alternative blocks: " << branch.size()
      << ", total difficulty " << theirs << " against " << ours << (isCheckpoint ? ", there is a checkpoint in it" : "");
    if (!switchToBranch(branch, isCheckpoint, bvc)) {
      bvc.m_verification_failed = true;
      return false;
    }
    bvc.m_added_to_main_chain = true;
    bvc.m_switched_to_alt_chain = true;
    return true;
  }

  logger(INFO, BRIGHT_BLUE) << "ALTERNATIVE BLOCK ADDED: " << hash << ", height " << *root + static_cast<uint32_t>(branch.size()) << " of " << m_blocks.size() - 1
    << ", difficulty " << difficulty << ", proof of work " << proof;
  if (sendNewAlternativeBlockMessage) {
    sendMessage(BlockchainMessage(NewAlternativeBlockMessage(hash)));
  }
  return true;
}

// The same as for the next block of the main chain, only the last blocks are those of the branch
difficulty_type Blockchain::difficultyInBranch(const Branch& branch, uint32_t height) {
  const size_t wanted = m_currency.difficultyBlocksCount();
  std::vector<uint64_t> timestamps;
  std::vector<difficulty_type> difficulties;

  if (branch.size() < wanted) {
    const uint64_t end = height - branch.size();
    // The very first block is not counted
    for (uint64_t i = std::max<uint64_t>(1, end - std::min<uint64_t>(end, wanted - branch.size())); i < end; ++i) {
      const BlockEntry& entry = m_blocks[i];
      timestamps.push_back(entry.bl.timestamp);
      difficulties.push_back(entry.cumulative_difficulty);
    }
  }
  for (size_t i = branch.size() - std::min(branch.size(), wanted); i < branch.size(); ++i) {
    timestamps.push_back(branch[i].entry->bl.timestamp);
    difficulties.push_back(branch[i].entry->cumulative_difficulty);
  }
  return m_currency.nextDifficulty(timestamps, difficulties, height);
}

bool Blockchain::switchToBranch(const Branch& branch, bool forgetOldBlocks, block_verification_context& bvc) {
  const Lock lock(m_blockchain_lock);
  const uint32_t splitHeight = branch.front().entry->height;

  // The former rule: a branch without some of our payments is refused, however much work is behind it.
  if (!m_currency.forkedAt(branch.back().entry->height)) {
    std::unordered_set<Crypto::Hash> theirs;
    for (const BranchBlock& block : branch) {
      theirs.insert(block.entry->bl.transactionHashes.begin(), block.entry->bl.transactionHashes.end());
    }
    for (uint64_t height = m_blocks.size(); height-- > splitHeight;) {
      for (const Crypto::Hash& hash : m_blocks[height].bl.transactionHashes) {
        if (theirs.count(hash) == 0) {
          logger(ERROR, BRIGHT_RED) << "Attempting to switch to an alternate chain, but it lacks transaction " << hash << " from main chain, rejected";
          bvc.m_another_branch = true;
          return false;
        }
      }
    }
  }

  std::list<Block> oldBlocks;
  while (m_blocks.size() > splitHeight) {
    oldBlocks.push_front(m_blocks.back().bl);
    popBlock();
  }

  for (size_t i = 0; i < branch.size(); ++i) {
    block_verification_context result{};
    // A copy: the entry goes away if the block is wrong
    const Block block = branch[i].entry->bl;
    if (pushBlock(block, result)) {
      continue;
    }
    logger(INFO, BRIGHT_WHITE) << "Failed to switch to alternative blockchain, its block " << branch[i].hash << " is wrong";
    returnFromBranch(oldBlocks, splitHeight);
    for (; i < branch.size(); ++i) {
      eraseAlternativeBlock(branch[i].hash);
    }
    return false;
  }

  std::vector<Crypto::Hash> changed{branch.front().entry->bl.previousBlockHash};
  for (const BranchBlock& block : branch) {
    changed.push_back(block.hash);
  }

  if (!forgetOldBlocks) {
    for (const Block& block : oldBlocks) {
      block_verification_context result{};
      if (!addAlternativeBlock(block, get_block_hash(block), result, false)) {
        // The lowest one may already be too deep. Its branch is dead anyway, it used to be a reason to undo everything.
        logger(DEBUGGING) << "The former block " << get_block_hash(block) << " is not kept as an alternative one";
      }
    }
  }
  for (size_t i = 1; i < changed.size(); ++i) {
    eraseAlternativeBlock(changed[i]);
  }

  sendMessage(BlockchainMessage(ChainSwitchMessage(std::move(changed))));
  logger(INFO, BRIGHT_CYAN) << "REORGANIZE SUCCESS on height: " << splitHeight << ", new blockchain size: " << m_blocks.size();
  return true;
}

bool Blockchain::returnFromBranch(const std::list<Block>& oldBlocks, uint32_t splitHeight) {
  while (m_blocks.size() > splitHeight) {
    popBlock();
  }
  for (const Block& block : oldBlocks) {
    block_verification_context result{};
    if (!pushBlock(block, result)) {
      logger(ERROR, BRIGHT_RED) << "PANIC!!! failed to add (again) block while chain switching during the rollback!";
      return false;
    }
  }
  logger(INFO, BRIGHT_WHITE) << "Rollback success.";
  return true;
}

void Blockchain::eraseAlternativeBlock(const Crypto::Hash& hash) {
  const auto place = m_alternativeBlocks.find(hash);
  if (place != m_alternativeBlocks.end()) {
    m_alternativeByHeight.remove(place->second.bl);
    m_alternativeBlocks.erase(place);
  }
}

void Blockchain::forgetOldBranches() {
  if (m_alternativeBlocks.empty() || m_blocks.size() % 100 != 0) {
    return;
  }
  std::vector<Crypto::Hash> old;
  for (const auto& [hash, entry] : m_alternativeBlocks) {
    if (entry.height + DEAD_BRANCHES_KEPT < m_blocks.size()) {
      old.push_back(hash);
    }
  }
  for (const Crypto::Hash& hash : old) {
    eraseAlternativeBlock(hash);
  }
}

}
