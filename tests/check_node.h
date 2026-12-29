// Mines a block in the core of a node under check.
#pragma once

#include "CryptoNoteCore/Core.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/Miner.h"
#include "CryptoNoteCore/TransactionExtra.h"

namespace check {

// The next block for the core, without the proof of work.
inline bool prepare(CryptoNote::core& core, CryptoNote::Block& block, CryptoNote::difficulty_type& difficulty) {
  using namespace CryptoNote;
  const AccountPublicAddress address{generateKeyPair().publicKey, generateKeyPair().publicKey};
  uint32_t height = 0;
  return core.get_block_template(block, address, difficulty, height, {});
}

inline bool prove(CryptoNote::Block& block, CryptoNote::difficulty_type difficulty) {
  using namespace CryptoNote;
  // The proof of work covers the outer block, and the outer block names ours.
  if (block.majorVersion >= BLOCK_MAJOR_VERSION_3) {
    TransactionExtraMergeMiningTag tag;
    tag.depth = 0;
    if (!get_aux_block_header_hash(block, tag.merkleRoot)) {
      return false;
    }
    block.rootBlock.baseTransaction.extra.clear();
    if (!appendMergeMiningTagToExtra(block.rootBlock.baseTransaction.extra, tag)) {
      return false;
    }
  }

  Crypto::cn_context context;
  return miner::find_nonce_for_given_block(context, block, difficulty);
}

// Quick only for the first few blocks: the difficulty of a new chain grows fast.
inline bool mine(CryptoNote::core& core) {
  CryptoNote::Block block{};
  CryptoNote::difficulty_type difficulty = 0;
  return prepare(core, block, difficulty) && prove(block, difficulty) && core.handle_block_found(block);
}

// As if each block had taken much longer than it should: the difficulty falls to nothing, and there may be thousands of them.
inline bool mineInThePast(CryptoNote::core& core) {
  CryptoNote::Block block{};
  CryptoNote::Block previous{};
  CryptoNote::difficulty_type difficulty = 0;
  if (!core.getBlockByHash(core.get_tail_id(), previous) || !prepare(core, block, difficulty)) {
    return false;
  }
  block.timestamp = previous.timestamp + 10 * CryptoNote::parameters::DIFFICULTY_TARGET;
  return prove(block, difficulty) && core.handle_block_found(block);
}

}  // namespace check
