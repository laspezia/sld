// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//
// The chain: what is in it, what may be added to it, and which of two branches is the right one. The code is in four files:
//   Blockchain.cpp          the start, adding blocks and taking them off
//   BlockchainRules.cpp     whether a block and its transactions are good
//   BlockchainBranches.cpp  other branches and going over to them
//   BlockchainQueries.cpp   answers to everybody who asks
#pragma once

#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Common/ObserverManager.h"
#include "CryptoNoteCore/BlockchainIndices.h"
#include "CryptoNoteCore/BlockchainMessages.h"
#include "CryptoNoteCore/ChainStore.h"
#include "CryptoNoteCore/Checkpoints.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/Currency.h"
#include "CryptoNoteCore/IBlockchainStorageObserver.h"
#include "CryptoNoteCore/ITransactionValidator.h"
#include "CryptoNoteCore/IntrusiveLinkedList.h"
#include "CryptoNoteCore/MessageQueue.h"
#include "CryptoNoteCore/ParallelChecker.h"
#include "CryptoNoteCore/StoredBlocks.h"
#include "CryptoNoteCore/TransactionPool.h"
#include "Logging/LoggerRef.h"

#undef ERROR

namespace CryptoNote {

struct NOTIFY_REQUEST_GET_OBJECTS_request;
struct NOTIFY_RESPONSE_GET_OBJECTS_request;
struct COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS_request;
struct COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS_response;

class Blockchain : public ITransactionValidator {
public:
  using TransactionIndex = TransactionPosition;

  Blockchain(const Currency& currency, tx_memory_pool& pool, Logging::ILogger& logger);

  bool addObserver(IBlockchainStorageObserver* observer) { return m_observerManager.add(observer); }
  bool removeObserver(IBlockchainStorageObserver* observer) { return m_observerManager.remove(observer); }
  bool addMessageQueue(MessageQueue<BlockchainMessage>& messageQueue) { return m_messageQueueList.insert(messageQueue); }
  bool removeMessageQueue(MessageQueue<BlockchainMessage>& messageQueue) { return m_messageQueueList.remove(messageQueue); }

  // ---- The start and the end

  void setCheckpoints(Checkpoints&& checkpoints) { m_checkpoints = std::move(checkpoints); }
  // 0 - half of what the processor has
  void setCheckThreads(unsigned count) { m_checks.setThreads(count); }
  bool init(const std::string& folder, bool loadExisting);
  // Those that are known and new ones from our own chain, to be given to other nodes
  std::map<uint32_t, Crypto::Hash> makeCheckpoints();
  uint32_t blocksAboveCheckpoints();
  bool deinit();

  // ---- Adding blocks and taking them off

  // These blocks are going to be added next
  void prepareBlocks(std::vector<ParallelChecker::Work> blocks);
  // The transactions of the block have to be in the pool
  bool addNewBlock(const Block& block, block_verification_context& bvc);
  // Takes the blocks above the height off. False: there are none
  bool rollbackBlockchainTo(uint32_t height);

  // ---- ITransactionValidator: the pool asks

  bool checkTransactionInputs(const Transaction& tx, BlockInfo& maxUsedBlock) override;
  bool checkTransactionInputs(const Transaction& tx, BlockInfo& maxUsedBlock, BlockInfo& lastFailed) override;
  bool haveSpentInputs(const Transaction& tx) override;
  bool checkTransactionSize(size_t blobSize) override;

  // ---- What there is in the chain

  uint32_t getCurrentBlockchainHeight() const;  // the number of blocks
  Crypto::Hash getTailId() const;
  Crypto::Hash getTailId(uint32_t& height) const;
  Crypto::Hash getBlockIdByHeight(uint32_t height) const;
  // The last block, the reward for the next one depends on it. Nothing while there is only the very first one.
  Crypto::Hash getPrevBlockHash() const;
  std::vector<Crypto::Hash> getBlockIds(uint32_t startHeight, uint32_t maxCount) const;
  bool haveBlock(const Crypto::Hash& id) const;
  bool isBlockInMainChain(const Crypto::Hash& id) const;
  bool getBlockByHash(const Crypto::Hash& hash, Block& block);
  bool getBlockHeight(const Crypto::Hash& id, uint32_t& height) const;
  bool getBlocks(uint32_t start, uint32_t count, std::list<Block>& blocks, std::list<Transaction>& txs);
  bool getBlocks(uint32_t start, uint32_t count, std::list<Block>& blocks);
  // The blocks from this height on with their transactions, until it says "enough"
  using BlockVisitor = std::function<bool(const Crypto::Hash& hash, const Block& block, const std::vector<const Transaction*>& transactions, uint64_t bytes)>;
  void visitBlocks(uint32_t start, uint32_t count, const BlockVisitor& visitor);
  uint64_t getBlockTimestamp(uint32_t height);
  bool getBlockSize(const Crypto::Hash& hash, size_t& size);
  bool getBackwardBlocksSize(size_t fromHeight, std::vector<size_t>& sizes, size_t count);
  uint64_t getCurrentCumulativeBlocksizeLimit() const { return m_blockSizeLimit; }
  uint8_t for_height_get_block_major_version(uint64_t height) const;
  bool isInCheckpointZone(uint32_t height) const { return m_checkpoints.is_in_checkpoint_zone(height); }

  difficulty_type getDifficultyForNextBlock();
  difficulty_type blockDifficulty(size_t height);
  uint64_t getCoinsInCirculation();
  uint64_t coinsEmittedAtHeight(uint64_t height);
  bool getAlreadyGeneratedCoins(const Crypto::Hash& hash, uint64_t& generatedCoins);

  bool haveTransaction(const Crypto::Hash& id) const;
  size_t getTotalTransactions() const;
  bool getGeneratedTransactionsNumber(uint32_t height, uint64_t& generatedTransactions) const;
  bool getBlockContainingTransaction(const Crypto::Hash& txId, Crypto::Hash& blockId, uint32_t& blockHeight) const;
  bool getTransactionOutputGlobalIndexes(const Crypto::Hash& txId, std::vector<uint32_t>& indexes);
  bool getTransactionIdsByPaymentId(const Crypto::Hash& paymentId, std::vector<Crypto::Hash>& transactionHashes) const;
  bool getBlockIdsByTimestamp(uint64_t timestampBegin, uint64_t timestampEnd, uint32_t limit, std::vector<Crypto::Hash>& hashes, uint32_t& count) const;
  // The first block not earlier than the time, with a reserve for clocks that are wrong
  bool getLowerBound(uint64_t timestamp, uint64_t startOffset, uint32_t& height);

  // The outputs that may be the real one behind an input: the transaction and the number in it. False if some are not there.
  bool getInputOutputs(const KeyInput& input, std::vector<std::pair<Crypto::Hash, size_t>>& outputs);
  bool getMultisigOutputReference(const MultisignatureInput& input, std::pair<Crypto::Hash, size_t>& output);
  bool get_out_by_msig_gindex(uint64_t amount, uint64_t index, MultisignatureOutput& output);
  bool getRandomOutsByAmount(const COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS_request& req, COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS_response& res);

  bool getAlternativeBlocks(std::list<Block>& blocks) const;
  uint32_t getAlternativeBlocksCount() const;
  bool getOrphanBlockIdsByHeight(uint32_t height, std::vector<Crypto::Hash>& blockHashes);

  // ---- The talk with other nodes

  // The ids at the distances 0, 1, 3, 7 ... from the last block and the very first one at the end
  std::vector<Crypto::Hash> buildSparseChain() const;
  std::vector<Crypto::Hash> buildSparseChain(const Crypto::Hash& startBlockId) const;
  // The height of the first of these blocks that we have too
  uint32_t findBlockchainSupplement(const std::vector<Crypto::Hash>& ids) const;
  std::vector<Crypto::Hash> findBlockchainSupplement(const std::vector<Crypto::Hash>& remoteBlockIds, size_t maxCount, uint32_t& totalBlockCount, uint32_t& startBlockIndex) const;
  bool handleGetObjects(NOTIFY_REQUEST_GET_OBJECTS_request& arg, NOTIFY_RESPONSE_GET_OBJECTS_request& rsp);

  // ---- For the console

  void print_blockchain(uint64_t start, uint64_t end);
  void print_blockchain_index();
  void print_blockchain_outs(const std::string& file);

  template <typename Ids, typename Blocks, typename Missed>
  bool getBlocks(const Ids& ids, Blocks& blocks, Missed& missed) {
    const Lock lock(m_blockchain_lock);
    for (const auto& id : ids) {
      if (const auto height = m_store->blockHeight(id)) {
        blocks.push_back(m_blocks[*height].bl);
      } else {
        missed.push_back(id);
      }
    }
    return true;
  }

  template <typename Ids, typename Transactions, typename Missed>
  void getBlockchainTransactions(const Ids& ids, Transactions& txs, Missed& missed) {
    const Lock lock(m_blockchain_lock);
    for (const auto& id : ids) {
      if (const auto position = m_store->transaction(id)) {
        txs.push_back(transactionAt(*position).tx);
      } else {
        missed.push_back(id);
      }
    }
  }

  template <typename Ids, typename Transactions, typename Missed>
  void getTransactions(const Ids& ids, Transactions& txs, Missed& missed, bool checkPool = false) {
    if (!checkPool) {
      getBlockchainTransactions(ids, txs, missed);
      return;
    }
    std::lock_guard<decltype(m_tx_pool)> poolLock(m_tx_pool);
    getBlockchainTransactions(ids, txs, missed);
    const auto notInChain = std::move(missed);
    missed.clear();
    m_tx_pool.getTransactions(notInChain, txs, missed);
  }

private:
  friend class LockedBlockchainStorage;
  using Lock = std::lock_guard<std::recursive_mutex>;

  // These two are written to the file as they are, their fields and the order of the fields must not change.
  struct TransactionEntry {
    Transaction tx;
    std::vector<uint32_t> m_global_output_indexes;

    void serialize(ISerializer& s) {
      s(tx, "tx");
      s(m_global_output_indexes, "indexes");
    }
  };

  struct BlockEntry {
    Block bl;
    uint32_t height = 0;
    uint64_t block_cumulative_size = 0;
    difficulty_type cumulative_difficulty = 0;
    uint64_t already_generated_coins = 0;
    std::vector<TransactionEntry> transactions;  // the miner's one is the first

    void serialize(ISerializer& s) {
      s(bl, "block");
      s(height, "height");
      s(block_cumulative_size, "block_cumulative_size");
      s(cumulative_difficulty, "cumulative_difficulty");
      s(already_generated_coins, "already_generated_coins");
      s(transactions, "transactions");
    }
  };
  using Blocks = StoredBlocks<BlockEntry>;

  // A block of another branch. The entries of an unordered map stay where they are.
  struct BranchBlock {
    Crypto::Hash hash;
    const BlockEntry* entry;
  };
  // From the one that stands on the main chain upwards
  using Branch = std::vector<BranchBlock>;

  // Blockchain.cpp
  void importBlocks();
  void followCheckpoints();
  bool importBlock(const BlockEntry& block, uint64_t offset, uint32_t bytes);
  bool pushBlock(const Block& block, block_verification_context& bvc);
  bool pushBlock(const Block& block, const std::vector<Transaction>& transactions, block_verification_context& bvc);
  bool addBlock(const Block& block, const std::vector<Transaction>& transactions);
  void popBlock();
  void removeLastBlock();
  bool pushTransaction(BlockEntry& block, const Transaction& tx, const Crypto::Hash& hash);
  bool indexTransaction(const Transaction& tx, const Crypto::Hash& hash, TransactionIndex position, std::vector<uint32_t>& outputIndexes);
  void popTransaction(const Transaction& tx, const Crypto::Hash& hash);
  void popTransactions(const BlockEntry& block);
  bool loadTransactions(const Block& block, std::vector<Transaction>& transactions);
  void saveTransactions(const std::vector<Transaction>& transactions);
  void updateBlockSizeLimit();
  void sendMessage(const BlockchainMessage& message);

  // BlockchainRules.cpp
  bool checkBlockVersion(const Block& block, const Crypto::Hash& hash) const;
  // A block of a program that does not know of the fork
  bool isOfOldRules(const Block& block) const;
  bool checkRootBlockSize(const Block& block, const Crypto::Hash& hash) const;
  bool checkCumulativeBlockSize(const Crypto::Hash& hash, size_t size, uint64_t height) const;
  bool checkTimestamp(const Block& block);
  bool checkTimestamp(std::vector<uint64_t> previous, const Block& block) const;
  bool checkMinerTransactionForm(const Block& block, uint32_t height) const;
  bool checkMinerReward(const Block& block, uint32_t height, size_t size, uint64_t generatedCoins, uint64_t fee, uint64_t& reward, int64_t& emissionChange);
  bool checkTransactionInputs(const Transaction& tx, BlockInfo& maxUsedBlock, BlockInfo* tail);
  bool checkTransactionInputs(const Transaction& tx, uint32_t* maxUsedHeight = nullptr);
  bool checkKeyInput(const Transaction& tx, const Crypto::Hash& prefixHash, size_t number, uint32_t* maxUsedHeight);
  bool checkMultisignatureInput(const Transaction& tx, const Crypto::Hash& prefixHash, size_t number, uint32_t* maxUsedHeight);
  bool checkTransactionOutputs(const Transaction& tx) const;
  std::optional<Ring> readRing(const KeyInput& input) const;
  bool isUnlocked(uint64_t unlockTime) const;

  // BlockchainBranches.cpp
  bool addAlternativeBlock(const Block& block, const Crypto::Hash& hash, block_verification_context& bvc, bool sendNewAlternativeBlockMessage = true);
  bool switchToBranch(const Branch& branch, bool forgetOldBlocks, block_verification_context& bvc);
  bool returnFromBranch(const std::list<Block>& oldBlocks, uint32_t splitHeight);
  difficulty_type difficultyInBranch(const Branch& branch, uint32_t height);
  void eraseAlternativeBlock(const Crypto::Hash& hash);
  void forgetOldBranches();

  const TransactionEntry& transactionAt(TransactionIndex position) { return m_blocks[position.block].transactions[position.transaction]; }

  const Currency& m_currency;
  tx_memory_pool& m_tx_pool;
  mutable std::recursive_mutex m_blockchain_lock;
  Tools::ObserverManager<IBlockchainStorageObserver> m_observerManager;
  IntrusiveLinkedList<MessageQueue<BlockchainMessage>> m_messageQueueList;

  std::unique_ptr<ChainStore> m_store;
  Blocks m_blocks;
  size_t m_blockSizeLimit = 0;
  std::unordered_map<Crypto::Hash, BlockEntry> m_alternativeBlocks;
  OrphanBlocksIndex m_alternativeByHeight;
  Checkpoints m_checkpoints;
  ParallelChecker m_checks;

  Logging::LoggerRef logger;
};

class LockedBlockchainStorage {
public:
  explicit LockedBlockchainStorage(Blockchain& chain) : m_chain(chain), m_lock(chain.m_blockchain_lock) {}
  LockedBlockchainStorage(const LockedBlockchainStorage&) = delete;
  LockedBlockchainStorage& operator=(const LockedBlockchainStorage&) = delete;

  Blockchain* operator->() { return &m_chain; }

private:
  Blockchain& m_chain;
  std::lock_guard<std::recursive_mutex> m_lock;
};

}
