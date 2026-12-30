// The chain on the disk: the blocks one after another in chain.data, and an index that finds everything in them.
#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "BlockFile.h"
#include "KeyValueStore.h"
#include "crypto/crypto.h"
#include "crypto/hash.h"

namespace CryptoNote {

struct TransactionPosition {
  uint32_t block;
  uint16_t transaction;

  bool operator==(const TransactionPosition&) const = default;
};

struct OutputPosition {
  TransactionPosition transaction;
  uint16_t output;

  bool operator==(const OutputPosition&) const = default;
};

// The index can be made again from chain.data at any time, there is nothing in it that is not in the blocks.
//
// The changes gather in memory and reach the disk together. After a power failure the chain is a little shorter, but
// whole: first the blocks are pushed down to the disk, then one record tells how many of them there are. Blocks taken off
// the end are not written over until that record forgets about them.
class ChainStore {
public:
  explicit ChainStore(const std::filesystem::path& folder, const std::string& blocksFileName);
  ~ChainStore();

  // ---- blocks
  uint32_t blockCount() const { return m_blockCount; }
  // The number of all transactions in the blocks up to this one
  uint64_t transactionCount() const { return m_transactionCount; }
  std::optional<uint64_t> transactionCountAt(uint32_t height) const;

  void pushBlock(const Crypto::Hash& hash, uint64_t timestamp, uint32_t transactions, std::string_view data);
  void popBlock(uint64_t timestamp);
  std::string blockData(uint32_t height) const;
  // So many blocks in a row. They lie in the file one after another, and one long reading is much quicker than many short ones.
  std::vector<std::string> blocksData(uint32_t first, uint32_t count) const;

  Crypto::Hash blockHash(uint32_t height) const;
  std::vector<Crypto::Hash> blockHashes(uint32_t height, uint32_t maxCount) const;
  std::optional<uint32_t> blockHeight(const Crypto::Hash& hash) const;
  // Up to the limit of hashes, returns how many blocks there are in the time interval
  uint32_t blocksByTime(uint64_t from, uint64_t to, uint32_t limit, std::vector<Crypto::Hash>& hashes) const;

  // ---- transactions
  std::optional<TransactionPosition> transaction(const Crypto::Hash& hash) const;
  // false: there is one already
  bool addTransaction(const Crypto::Hash& hash, TransactionPosition position);
  bool removeTransaction(const Crypto::Hash& hash);

  std::vector<Crypto::Hash> transactionsByPaymentId(const Crypto::Hash& paymentId) const;
  void addPaymentId(const Crypto::Hash& paymentId, const Crypto::Hash& transaction);
  void removePaymentId(const Crypto::Hash& paymentId, const Crypto::Hash& transaction);

  // ---- coins
  bool isSpent(const Crypto::KeyImage& image) const;
  bool addSpent(const Crypto::KeyImage& image);
  bool removeSpent(const Crypto::KeyImage& image);

  // The outputs of each amount are numbered in the order of their appearance: these numbers stand in the inputs.
  uint32_t outputCount(uint64_t amount) const;
  std::optional<OutputPosition> output(uint64_t amount, uint32_t index) const;
  uint32_t pushOutput(uint64_t amount, const OutputPosition& position);
  void popOutput(uint64_t amount);
  std::vector<uint64_t> outputAmounts() const;

  // The same for the outputs that need several signatures. Spending such an output is a mark on it.
  uint32_t multisignatureCount(uint64_t amount) const;
  std::optional<OutputPosition> multisignature(uint64_t amount, uint32_t index, bool& isUsed) const;
  uint32_t pushMultisignature(uint64_t amount, const OutputPosition& position);
  void popMultisignature(uint64_t amount);
  void useMultisignature(uint64_t amount, uint32_t index, bool isUsed);

  // Several changes that make sense only together: unless keep() has been called, whatever the reason, all of them are taken back.
  // Nothing may be committed meanwhile.
  class Together {
  public:
    explicit Together(ChainStore& store);
    ~Together();
    Together(const Together&) = delete;
    Together& operator=(const Together&) = delete;

    void keep();

  private:
    ChainStore& m_store;
    const uint32_t m_blockCount;
    const uint64_t m_transactionCount;
    const uint64_t m_end;
    const uint64_t m_freeFrom;
    bool m_isKept = false;
  };

  // ---- disk
  // Only between blocks: what is written must be a whole chain. commitIfTime() does it when enough has gathered.
  void commit();
  void commitIfTime();

  // Blocks that are in the file, but not in the index: the file of an old daemon, or the index has been deleted. While the
  // import goes on, the end of that old part is remembered with the rest. 0: there is nothing to import
  void startImport(uint64_t end) { m_importEnd = end; }
  uint64_t importEnd() const { return m_importEnd; }
  void finishImport();
  std::string readFile(uint64_t offset, size_t bytes) const { return m_blocks.read(offset, bytes); }
  uint64_t fileSize() const { return m_blocks.size(); }
  uint64_t fileEnd() const { return m_end; }
  // The block is already in the file at this place
  void adoptBlock(const Crypto::Hash& hash, uint64_t timestamp, uint32_t transactions, uint64_t offset, uint32_t bytes);

private:
  struct BlockRecord;

  BlockRecord blockRecord(uint32_t height) const;
  uint32_t count(char table, uint64_t amount) const;
  uint32_t push(char counts, char table, uint64_t amount, std::string value);
  void pop(char counts, char table, uint64_t amount);

  std::filesystem::path m_folder;
  BlockFile m_blocks;
  KeyValueStore m_index;

  uint32_t m_blockCount = 0;
  uint64_t m_transactionCount = 0;
  uint64_t m_end = 0;           // the end of the last block
  uint64_t m_importEnd = 0;
  uint64_t m_freeFrom = 0;      // nothing that the index on the disk knows of lies after this place
  std::chrono::steady_clock::time_point m_committed = std::chrono::steady_clock::now();
};

}
