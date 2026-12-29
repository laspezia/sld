// The two things in a block that take real time: its proof of work and the ring signatures of its transactions. While the chain is
// being caught up the next blocks are known in advance, and several threads do this work for them at once. The signatures that have
// been checked in the pool are not checked again in a block.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "crypto/crypto.h"
#include "crypto/hash.h"
#include "CryptoNoteCore/CryptoNoteBasic.h"

namespace CryptoNote {

// The outputs named in an input: one of them is spent, nobody knows which.
struct Ring {
  std::vector<Crypto::PublicKey> keys;
  std::vector<uint64_t> unlockTimes;
  uint32_t lastHeight = 0;
};

struct RingCheck {
  std::vector<uint64_t> unlockTimes;
  uint32_t lastHeight = 0;
  bool isSignatureRight = false;
  // Without it a coin could be spent eight times, each time with another image. The chain began to ask for it only at some height.
  bool isImageProper = false;
};

class ParallelChecker {
public:
  // Is called from several threads at once. Nothing if there are no such outputs.
  using RingReader = std::function<std::optional<Ring>(const KeyInput& input)>;

  struct Work {
    Block block;
    std::vector<Transaction> transactions;
  };

  // 0 - half of what the processor has
  void setThreads(unsigned count);

  // The chain must not change meanwhile
  void prepare(const std::vector<Work>& blocks, const RingReader& reader);
  // Some of the inputs of a transaction
  void prepare(const Transaction& transaction, size_t first, size_t count, const RingReader& reader);
  // Blocks have been taken off the chain: the same numbers mean other outputs now
  void forget();

  // The prepared result or a fresh one.
  // False if the block has no proper form
  bool proof(const Block& block, Crypto::Hash& result);
  // Nothing if there are no such outputs
  std::optional<RingCheck> ring(const Transaction& transaction, const Crypto::Hash& prefixHash, size_t input, const RingReader& reader);

private:
  struct Proof {
    uint8_t majorVersion;
    BinaryArray blob;
    Crypto::Hash result;
  };
  struct Input {
    const Transaction* transaction;
    Crypto::Hash prefixHash;
    size_t number;
    Crypto::Hash id;
    std::optional<Ring> ring;
    RingCheck result;
  };

  void addInputs(const Transaction& transaction, size_t first, size_t count, std::vector<Input>& inputs) const;
  void compute(std::vector<Proof> proofs, std::vector<Input> inputs, const RingReader& reader);
  void remember(const Crypto::Hash& id, RingCheck result);
  Crypto::cn_context& context(size_t number);
  static Crypto::Hash proofId(uint8_t majorVersion, BinaryArray blob);
  static Crypto::Hash ringId(const Transaction& transaction, const Crypto::Hash& prefixHash, size_t input);
  static RingCheck check(const Transaction& transaction, const Crypto::Hash& prefixHash, size_t input, Ring ring);

  std::vector<std::unique_ptr<Crypto::cn_context>> m_contexts;
  // By the hash of exactly the bytes the proof is computed from, and of the version
  std::unordered_map<Crypto::Hash, Crypto::Hash> m_proofs;
  std::unordered_map<Crypto::Hash, RingCheck> m_rings;
  unsigned m_threads = 1;
};

}
