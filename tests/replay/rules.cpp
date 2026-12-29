// The checks repeat Blockchain::pushBlock() and core::check_tx_semantic() without the daemon's indexes, which need
// gigabytes of memory. The arithmetic itself (hashes, reward, difficulty, signatures) is the daemon's own code.
#include <deque>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "Common/Math.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/Checkpoints.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "Logging/LoggerGroup.h"
#include "passes.h"

using namespace CryptoNote;

namespace replay {

uint32_t lastCheckpoint() {
  uint32_t last = 0;
  for (const auto& point : CHECKPOINTS) {
    last = std::max(last, point.height);
  }
  return last;
}

namespace {

constexpr uint32_t BATCH = 4096;
constexpr uint32_t NEW_CHECKPOINT_STEP = 25000;

struct OutputRef {
  uint64_t amount;
  uint32_t index;

  auto operator<=>(const OutputRef&) const = default;
};

struct SpentImage {
  Crypto::KeyImage image;
  uint32_t height;
};

uint8_t expectedVersion(uint32_t height) {
  if (height >= parameters::FORK_HEIGHT) return BLOCK_MAJOR_VERSION_5;
  if (height > Z_FORK_BLOCK_3) return BLOCK_MAJOR_VERSION_4;
  if (height > Z_FORK_BLOCK_2) return BLOCK_MAJOR_VERSION_3;
  if (height > Z_FORK_BLOCK_1) return BLOCK_MAJOR_VERSION_2;
  return BLOCK_MAJOR_VERSION_1;
}

uint64_t expectedUnlock(const Currency& currency, uint32_t height) {
  if (currency.forkedAt(height)) {
    return height + parameters::MINED_MONEY_UNLOCK_WINDOW_FORK;
  }
  if (height < parameters::INITIAL_BLOCKS_TO_SKIP_Z) {
    return height + 1;
  }
  if (height < parameters::RUSH_BLOCKS_Z + parameters::INITIAL_BLOCKS_TO_SKIP_Z) {
    return height + parameters::RUSH_REWARD_LOCK_Z;
  }
  return height + currency.minedMoneyUnlockWindow();
}

// What can be checked in a block without its neighbours.
struct Prepared {
  StoredBlock stored;
  Crypto::Hash hash;
  uint64_t size = 0;
  uint64_t fee = 0;
  uint64_t minerReward = 0;
  std::vector<Finding> findings;

  void broken(std::string kind, std::string detail = {}) { findings.push_back({std::move(kind), std::move(detail), true}); }
  void noted(std::string kind, std::string detail = {}) { findings.push_back({std::move(kind), std::move(detail), false}); }
};

void checkTransaction(Prepared& block, const Transaction& tx, const Crypto::Hash& promised, const Currency& currency) {
  size_t size = 0;
  Crypto::Hash hash;
  getObjectHash(tx, hash, size);
  const std::string id = Common::podToHex(hash);
  block.size += size;

  if (hash != promised) {
    block.broken("transaction is not the one named in the block", id);
  }
  if (tx.inputs.empty() || !check_inputs_types_supported(tx)) {
    block.broken("transaction with wrong inputs", id);
    return;
  }

  std::string error;
  if (!check_outs_valid(tx, &error)) {
    block.broken("transaction with wrong outputs", id + ' ' + error);
  }
  if (!check_money_overflow(tx)) {
    block.broken("transaction with a money overflow", id);
  }

  const uint64_t in = currency.getTransactionAllInputsAmount(tx);
  const uint64_t out = get_outs_money_amount(tx);
  if (in < out) {
    block.broken("transaction creates money", id + ' ' + std::to_string(in) + " -> " + std::to_string(out));
  }
  block.fee += in - out;

  if (hasDepositTerm(tx)) {
    block.broken("transaction with a deposit term", id);
  }
  if (!checkMultisignatureInputsDiff(tx)) {
    block.broken("transaction spends a multisignature output twice", id);
  }
  if (hasDuplicateRingMembers(tx)) {
    block.noted("repeated ring members", id);
  }
  if (tx.extra.size() > parameters::MEMPOOL_TX_EXTRA_LIMIT) {
    block.noted("extra is over the new pool limit", id + ' ' + std::to_string(tx.extra.size()));
  }

  const auto multisignature = [](const auto& items, auto type) {
    return std::any_of(items.begin(), items.end(), type);
  };
  if (multisignature(tx.inputs, [](const TransactionInput& i) { return i.type() == typeid(MultisignatureInput); }) ||
      multisignature(tx.outputs, [](const TransactionOutput& o) { return o.target.type() == typeid(MultisignatureOutput); })) {
    block.noted("multisignature transaction", id);
  }
}

void checkCoinbase(Prepared& block, uint32_t height, const Currency& currency) {
  const Transaction& tx = block.stored.block.baseTransaction;
  block.size += getObjectBinarySize(tx);
  if (tx.inputs.size() != 1 || tx.inputs[0].type() != typeid(BaseInput) || tx.signatures.size() > 1) {
    block.broken("wrong coinbase");
    return;
  }
  if (get_block_height(block.stored.block) != height) {
    block.broken("wrong height in the coinbase", std::to_string(get_block_height(block.stored.block)));
  }
  if (tx.unlockTime != expectedUnlock(currency, height)) {
    block.broken("wrong coinbase unlock height", std::to_string(tx.unlockTime));
  }

  std::string error;
  if (!check_outs_valid(tx, &error) || !check_outs_overflow(tx)) {
    block.broken("wrong coinbase outputs", error);
  }
  block.minerReward = get_outs_money_amount(tx);
}

Prepared prepare(std::span<const char> raw, uint32_t height, const Currency& currency) {
  Prepared result;
  try {
    result.stored = parseBlock(raw);
  } catch (const std::exception& e) {
    result.broken("block cannot be read", e.what());
    return result;
  }

  StoredBlock& stored = result.stored;
  const Block& block = stored.block;
  const BinaryArray again = writeBlock(stored);
  if (again.size() != raw.size() || !std::equal(again.begin(), again.end(), reinterpret_cast<const uint8_t*>(raw.data()))) {
    result.broken("block is written back differently");
  }

  result.hash = get_block_hash(block);
  if (stored.height != height) {
    result.broken("wrong stored height", std::to_string(stored.height));
  }
  if (block.majorVersion != expectedVersion(height)) {
    result.broken("wrong block version", std::to_string(block.majorVersion));
  }
  if (block.majorVersion >= BLOCK_MAJOR_VERSION_3) {
    const auto root = makeRootBlockSerializer(block, false, false);
    const size_t size = getObjectBinarySize(root);
    if (size > MAX_ROOT_BLOCK_SIZE_Z) {
      result.broken("root block is too big", std::to_string(size));
    }
  }

  checkCoinbase(result, height, currency);
  if (stored.transactions.size() != block.transactionHashes.size() + 1) {
    result.broken("wrong number of transactions");
    return result;
  }
  if (getObjectHash(stored.transactions[0].tx) != getObjectHash(block.baseTransaction)) {
    result.broken("the stored coinbase is not the one in the block");
  }
  for (size_t i = 1; i < stored.transactions.size(); ++i) {
    checkTransaction(result, stored.transactions[i].tx, block.transactionHashes[i - 1], currency);
  }
  return result;
}

// Blocks in order: what depends on the neighbours and on everything before.
class Walk {
public:
  Walk(const Currency& currency, Report& report) : m_currency(currency), m_report(report), m_checkpoints(m_silent) {
    for (const auto& point : CHECKPOINTS) {
      m_checkpoints.add_checkpoint(point.height, point.blockId);
    }
  }

  void block(const Prepared& prepared, uint32_t height) {
    for (const Finding& finding : prepared.findings) {
      m_report.add(height, finding);
    }

    const StoredBlock& stored = prepared.stored;
    const Block& block = stored.block;
    if (height == 0 ? prepared.hash != m_currency.genesisBlockHash() : block.previousBlockHash != m_previousHash) {
      broken(height, "the block does not follow the previous one");
    }
    if (!m_checkpoints.check_block(height, prepared.hash)) {
      broken(height, "checkpoint mismatch", Common::podToHex(prepared.hash));
    }

    timestamp(height, block);
    difficulty(height, stored);
    reward(height, prepared);
    outputs(height, stored);

    m_previousHash = prepared.hash;
    m_transactions += stored.transactions.size();
    if (height > lastCheckpoint() && height % NEW_CHECKPOINT_STEP == 0) {
      m_newCheckpoints.emplace_back(height, prepared.hash);
    }
  }

  void finish() {
    std::sort(m_images.begin(), m_images.end(), [](const SpentImage& a, const SpentImage& b) {
      const int order = std::memcmp(&a.image, &b.image, sizeof a.image);
      return order != 0 ? order < 0 : a.height < b.height;
    });
    for (size_t i = 1; i < m_images.size(); ++i) {
      if (m_images[i].image == m_images[i - 1].image) {
        broken(m_images[i].height, "the same coin is spent twice", Common::podToHex(m_images[i].image));
      }
    }

    compact();
    std::cout << "transactions " << m_transactions << ", spent outputs " << m_images.size() << ", outputs used in rings "
              << m_refs.size() << ", fees " << m_currency.formatAmount(m_fees) << '\n'
              << "coins " << m_currency.formatAmount(m_generated) << ", taken over the due reward "
              << m_currency.formatAmount(m_overpaid) << '\n'
              << "last block " << Common::podToHex(m_previousHash) << '\n';
    std::cout << "new checkpoints:\n";
    for (const auto& [height, hash] : m_newCheckpoints) {
      std::cout << "\t\t{ " << height << ",\t\"" << Common::podToHex(hash) << "\" },\n";
    }
  }

  std::vector<OutputRef> takeRefs() {
    m_images = {};
    return std::move(m_refs);
  }

private:
  void broken(uint32_t height, std::string kind, std::string detail = {}) {
    m_report.add(height, {std::move(kind), std::move(detail), true});
  }

  void timestamp(uint32_t height, const Block& block) {
    const size_t window = m_currency.timestampCheckWindow();
    if (m_times.size() >= window) {
      std::vector<uint64_t> last(m_times.end() - window, m_times.end());
      if (block.timestamp < Common::medianValue(last)) {
        broken(height, "the time is less than the median", std::to_string(block.timestamp));
      }
    }
  }

  void difficulty(uint32_t height, const StoredBlock& stored) {
    const difficulty_type expected = m_currency.nextDifficulty({m_times.begin(), m_times.end()}, {m_work.begin(), m_work.end()}, height);
    if (stored.cumulativeDifficulty != m_totalWork + expected) {
      broken(height, "wrong difficulty", std::to_string(stored.cumulativeDifficulty - m_totalWork) + " instead of " + std::to_string(expected));
    }

    m_totalWork = stored.cumulativeDifficulty;
    if (height > 0) {  // the daemon leaves the first block out of the window
      m_times.push_back(stored.block.timestamp);
      m_work.push_back(stored.cumulativeDifficulty);
      if (m_times.size() > m_currency.difficultyBlocksCount()) {
        m_times.pop_front();
        m_work.pop_front();
      }
    }
  }

  void reward(uint32_t height, const Prepared& prepared) {
    const StoredBlock& stored = prepared.stored;
    if (prepared.size != stored.cumulativeSize) {
      broken(height, "wrong stored size", std::to_string(stored.cumulativeSize) + " instead of " + std::to_string(prepared.size));
    }
    if (prepared.size > m_currency.maxBlockCumulativeSize(height)) {
      broken(height, "the block is too big", std::to_string(prepared.size));
    }

    std::vector<size_t> sizes(m_sizes.begin(), m_sizes.end());
    const size_t median = Common::medianValue(sizes);
    const Crypto::Hash lottery = height <= 1 ? NULL_HASH : m_previousHash;
    uint64_t due = 0;
    int64_t emission = 0;
    if (!m_currency.getBlockReward(median, prepared.size, m_generated, prepared.fee, height, due, emission, lottery)) {
      broken(height, "the block is over the limit of its time", std::to_string(prepared.size));
    } else if (height > 1) {
      const std::string sums = "taken " + m_currency.formatAmount(prepared.minerReward) + ", due " + m_currency.formatAmount(due) +
        ", fee " + m_currency.formatAmount(prepared.fee);
      if (!m_currency.isMinerRewardValid(prepared.minerReward, due, prepared.fee, height)) {
        broken(height, "wrong reward", sums);
      } else if (prepared.minerReward != due) {
        m_report.add(height, {"the reward is not exact", sums, false});
        m_overpaid += prepared.minerReward - due;
      }
    }

    m_generated += emission;
    m_fees += prepared.fee;
    if (m_generated != stored.generatedCoins) {
      broken(height, "wrong sum of coins", m_currency.formatAmount(stored.generatedCoins) + " instead of " + m_currency.formatAmount(m_generated));
      m_generated = stored.generatedCoins;
    }

    m_sizes.push_back(stored.cumulativeSize);
    if (m_sizes.size() > m_currency.rewardBlocksWindow()) {
      m_sizes.pop_front();
    }
  }

  void outputs(uint32_t height, const StoredBlock& stored) {
    for (const auto& [tx, globalIndexes] : stored.transactions) {
      for (const TransactionInput& input : tx.inputs) {
        if (input.type() != typeid(KeyInput)) {
          continue;
        }
        const KeyInput& key = std::get<KeyInput>(input);
        m_images.push_back({key.keyImage, height});
        for (const uint32_t index : relative_output_offsets_to_absolute(key.outputIndexes)) {
          m_refs.push_back({key.amount, index});
        }
      }

      if (globalIndexes.size() != tx.outputs.size()) {
        broken(height, "wrong number of stored output numbers");
        continue;
      }
      for (size_t i = 0; i < tx.outputs.size(); ++i) {
        auto& counters = tx.outputs[i].target.type() == typeid(KeyOutput) ? m_counts : m_multisignatureCounts;
        if (globalIndexes[i] != counters[tx.outputs[i].amount]++) {
          broken(height, "wrong stored output number");
        }
      }
    }

    if (m_refs.size() > m_compactAt) {
      compact();
      m_compactAt = std::max(m_compactAt, m_refs.size() * 2);
    }
  }

  void compact() {
    std::sort(m_refs.begin(), m_refs.end());
    m_refs.erase(std::unique(m_refs.begin(), m_refs.end()), m_refs.end());
  }

  const Currency& m_currency;
  Report& m_report;
  Logging::LoggerGroup m_silent;
  Checkpoints m_checkpoints;

  Crypto::Hash m_previousHash = NULL_HASH;
  std::deque<uint64_t> m_times;
  std::deque<difficulty_type> m_work;
  std::deque<size_t> m_sizes;
  difficulty_type m_totalWork = 0;
  uint64_t m_generated = 0;
  uint64_t m_fees = 0;
  uint64_t m_overpaid = 0;
  uint64_t m_transactions = 0;

  std::unordered_map<uint64_t, uint32_t> m_counts;
  std::unordered_map<uint64_t, uint32_t> m_multisignatureCounts;
  std::vector<SpentImage> m_images;
  std::vector<OutputRef> m_refs;
  size_t m_compactAt = 1 << 24;
  std::vector<std::pair<uint32_t, Crypto::Hash>> m_newCheckpoints;
};

// The outputs named in rings, and only them: all outputs of the chain would not fit into memory.
class RingOutputs {
public:
  struct Output {
    Crypto::PublicKey key;
    uint64_t unlockTime;
    bool seen;
  };

  explicit RingOutputs(std::vector<OutputRef> refs) : m_refs(std::move(refs)), m_outputs(m_refs.size()) {
    for (size_t i = 0; i < m_refs.size(); ++i) {
      m_cursors.try_emplace(m_refs[i].amount, Cursor{i, 0});
    }
  }

  void add(const Transaction& tx) {
    for (const TransactionOutput& output : tx.outputs) {
      if (output.target.type() != typeid(KeyOutput)) {
        continue;
      }
      const auto found = m_cursors.find(output.amount);
      if (found == m_cursors.end()) {
        continue;
      }
      auto& [next, number] = found->second;
      if (next < m_refs.size() && m_refs[next] == OutputRef{output.amount, number}) {
        m_outputs[next] = {std::get<KeyOutput>(output.target).key, tx.unlockTime, true};
        ++next;
      }
      ++number;
    }
  }

  const Output* find(uint64_t amount, uint32_t index) const {
    const OutputRef ref{amount, index};
    const auto found = std::lower_bound(m_refs.begin(), m_refs.end(), ref);
    if (found == m_refs.end() || *found != ref) {
      return nullptr;
    }
    const Output& output = m_outputs[found - m_refs.begin()];
    return output.seen ? &output : nullptr;
  }

private:
  struct Cursor {
    size_t next;
    uint32_t number;
  };

  std::vector<OutputRef> m_refs;
  std::vector<Output> m_outputs;
  std::unordered_map<uint64_t, Cursor> m_cursors;
};

struct Ring {
  uint32_t height;
  const Transaction* tx;
  Crypto::Hash prefix;  // the same for all inputs: some transactions have thousands of them
  size_t input;
  std::vector<const Crypto::PublicKey*> keys;
  std::vector<Finding> findings;
};

bool isMainSubgroup(const Crypto::KeyImage& image) {
  static const Crypto::KeyImage identity = {{0x01}};
  static const Crypto::KeyImage order = {{0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10}};
  return Crypto::scalarmultKey(image, order) == identity;
}

void checkRing(Ring& ring) {
  const KeyInput& input = std::get<KeyInput>(ring.tx->inputs[ring.input]);
  const auto& signatures = ring.tx->signatures[ring.input];

  // The daemon asks for this only after block 385000: before it a coin could have been spent several times over.
  if (!isMainSubgroup(input.keyImage)) {
    ring.findings.push_back({"forged key image", Common::podToHex(input.keyImage)});
  }
  if (ring.keys.size() == signatures.size() &&
      !Crypto::check_ring_signature(ring.prefix, input.keyImage, ring.keys, signatures.data())) {
    ring.findings.push_back({"wrong ring signature", Common::podToHex(getObjectHash(*ring.tx))});
  }
}

void collectRings(const StoredBlock& stored, uint32_t height, bool wanted, const Currency& currency, RingOutputs& outputs,
    std::vector<Ring>& rings) {
  for (const auto& [tx, globalIndexes] : stored.transactions) {
    const bool hasRings = wanted && !tx.signatures.empty();
    const Crypto::Hash prefix = hasRings ? getObjectHash(static_cast<const TransactionPrefix&>(tx)) : Crypto::Hash{};
    for (size_t i = 0; wanted && i < tx.inputs.size(); ++i) {
      if (tx.inputs[i].type() != typeid(KeyInput)) {
        continue;
      }
      const KeyInput& input = std::get<KeyInput>(tx.inputs[i]);
      Ring ring{height, &tx, prefix, i, {}, {}};
      for (const uint32_t index : relative_output_offsets_to_absolute(input.outputIndexes)) {
        const RingOutputs::Output* output = outputs.find(input.amount, index);
        if (output == nullptr) {
          ring.findings.push_back({"a ring names an output that does not exist yet", std::to_string(input.amount) + " #" + std::to_string(index)});
          continue;
        }
        const bool byHeight = output->unlockTime < currency.maxBlockHeight();
        const uint64_t reached = byHeight ? height - 1 + currency.lockedTxAllowedDeltaBlocks()
                                          : stored.block.timestamp + currency.lockedTxAllowedDeltaSeconds();
        if (reached < output->unlockTime) {
          ring.findings.push_back({byHeight ? "a ring names an output locked by height" : "a ring names an output locked by time",
            std::to_string(output->unlockTime)});
        }
        ring.keys.push_back(&output->key);
      }
      if (input.outputIndexes.empty() || input.outputIndexes.size() != tx.signatures[i].size()) {
        ring.findings.push_back({"wrong number of ring members", Common::podToHex(getObjectHash(tx))});
      }
      rings.push_back(std::move(ring));
    }
    outputs.add(tx);
  }
}

}  // namespace

void checkRules(ChainFile& chain, const Currency& currency, const Options& options, Report& report) {
  const uint32_t end = std::min(options.to, chain.size());
  std::vector<OutputRef> refs;
  {
    Walk walk(currency, report);
    Progress progress("rules", end);
    std::vector<Prepared> batch;
    for (uint32_t first = 0; first < end; first += BATCH) {
      const uint32_t count = std::min(BATCH, end - first);
      chain.read(first, count);
      batch.assign(count, {});
      forEach(count, options.threads, [&](size_t i, unsigned) {
        const uint32_t height = first + static_cast<uint32_t>(i);
        batch[i] = prepare(chain.raw(height), height, currency);
      });
      for (uint32_t i = 0; i < count; ++i) {
        walk.block(batch[i], first + i);
      }
      progress.at(first + count);
    }
    walk.finish();
    refs = walk.takeRefs();
  }

  RingOutputs outputs(std::move(refs));
  Progress progress("rings", end);
  uint64_t checked = 0;
  std::vector<StoredBlock> blocks;
  std::vector<Ring> rings;
  for (uint32_t first = 0; first < end; first += BATCH) {
    const uint32_t count = std::min(BATCH, end - first);
    chain.read(first, count);
    blocks.assign(count, {});
    rings.clear();
    forEach(count, options.threads, [&](size_t i, unsigned) {
      try {
        blocks[i] = parseBlock(chain.raw(first + static_cast<uint32_t>(i)));
      } catch (const std::exception&) {
        blocks[i] = {};  // the first pass has already reported it
      }
    });
    for (uint32_t i = 0; i < count; ++i) {
      collectRings(blocks[i], first + i, first + i >= options.from, currency, outputs, rings);
    }
    forEach(rings.size(), options.threads, [&](size_t i, unsigned) { checkRing(rings[i]); });
    for (const Ring& ring : rings) {
      for (const Finding& finding : ring.findings) {
        if (currency.isKnownForgery(ring.height, *ring.tx)) {
          report.add(ring.height, {"the known forgery, see KNOWN_FORGERY", finding.kind + " " + finding.detail, false});
        } else {
          report.add(ring.height, finding);
        }
      }
    }
    checked += rings.size();
    progress.at(first + count);
  }
  std::cout << "ring signatures " << checked << '\n';
}

}  // namespace replay
