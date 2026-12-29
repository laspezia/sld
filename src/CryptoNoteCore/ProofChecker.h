// The proofs of work of the blocks we receive. One takes milliseconds, everything else in a block takes much less, so while the
// chain is being caught up the proofs of the next blocks are computed by several threads in advance.
#pragma once

#include <memory>
#include <unordered_map>
#include <vector>

#include "crypto/hash.h"
#include "CryptoNoteCore/CryptoNoteBasic.h"

namespace CryptoNote {

class ProofChecker {
public:
  // 0 - half of what the processor has
  void setThreads(unsigned count);

  // Forgets the previous ones
  void prepare(const std::vector<Block>& blocks);

  // The prepared one or computed now. False if the block has no proper form.
  bool proof(const Block& block, Crypto::Hash& result);

private:
  Crypto::cn_context& context(size_t number);

  std::vector<std::unique_ptr<Crypto::cn_context>> m_contexts;
  // By the hash of exactly the bytes the proof is computed from
  std::unordered_map<Crypto::Hash, Crypto::Hash> m_ready;
  unsigned m_threads = 1;
};

}
