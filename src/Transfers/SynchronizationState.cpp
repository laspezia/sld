// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "SynchronizationState.h"

#include <algorithm>
#include <cassert>
#include <optional>
#include <stdexcept>

#include "Common/StdInputStream.h"
#include "Common/StdOutputStream.h"
#include "Serialization/BinaryInputStreamSerializer.h"
#include "Serialization/BinaryOutputStreamSerializer.h"
#include "CryptoNoteCore/CryptoNoteSerialization.h"

using namespace Common;

namespace CryptoNote {

SynchronizationState::ShortHistory SynchronizationState::getShortHistory(uint32_t localHeight) const {
  ShortHistory history;
  const uint32_t count = std::min(m_blockchain.size(), localHeight + 1);
  if (count == 0) {
    return history;
  }

  // A height whose hash is not kept is replaced by the nearest kept one below it.
  std::optional<uint32_t> last;
  const auto add = [&](uint32_t height) {
    const uint32_t kept = *m_blockchain.nearestKept(height);
    if (kept != last) {
      history.push_back(*m_blockchain.find(kept));
      last = kept;
    }
  };

  // The last ten blocks one by one, then further and further apart, the first block at the end.
  uint64_t back = 1;
  uint64_t step = 1;
  for (int i = 0; back < count; ++i) {
    add(static_cast<uint32_t>(count - back));
    back += i < 10 ? 1 : step *= 2;
  }
  if (last != 0u) {
    add(0);
  }

  return history;
}

SynchronizationState::CheckResult SynchronizationState::checkInterval(const BlockchainInterval& interval) const {
  if (interval.startHeight > m_blockchain.size()) {
    throw std::runtime_error("the node has skipped blocks that the wallet has not seen");
  }

  CheckResult result = { false, 0, false, 0 };

  const uint32_t intervalEnd = interval.startHeight + static_cast<uint32_t>(interval.blocks.size());
  const uint32_t iterationEnd = std::min(m_blockchain.size(), intervalEnd);

  // The first block after the last one that is certainly the same. Most of the old hashes are not kept, so the branches
  // may have parted before the difference is seen: everything after the last known equal block is taken again.
  uint32_t sameEnd = interval.startHeight;
  for (uint32_t i = interval.startHeight; i < iterationEnd; ++i) {
    const Crypto::Hash* known = m_blockchain.find(i);
    if (known == nullptr) {
      continue;
    }
    if (*known != interval.blocks[i - interval.startHeight]) {
      result.detachRequired = true;
      result.detachHeight = sameEnd;
      result.hasNewBlocks = true;
      result.newBlockHeight = sameEnd;
      return result;
    }
    sameEnd = i + 1;
  }

  if (intervalEnd > m_blockchain.size()) {
    result.hasNewBlocks = true;
    result.newBlockHeight = m_blockchain.size();
  }

  return result;
}

void SynchronizationState::detach(uint32_t height) {
  assert(height < m_blockchain.size());
  m_blockchain.truncate(height);
}

void SynchronizationState::addBlocks(const Crypto::Hash* blockHashes, uint32_t height, uint32_t count) {
  assert(blockHashes);
  assert(m_blockchain.size() == height);
  m_blockchain.append({blockHashes, count});
}

uint32_t SynchronizationState::getHeight() const {
  return m_blockchain.size();
}

void SynchronizationState::save(std::ostream& os) {
  StdOutputStream stream(os);
  CryptoNote::BinaryOutputStreamSerializer s(stream);
  serialize(s, "state");
}

void SynchronizationState::load(std::istream& in) {
  StdInputStream stream(in);
  CryptoNote::BinaryInputStreamSerializer s(stream);
  serialize(s, "state");
}

CryptoNote::ISerializer& SynchronizationState::serialize(CryptoNote::ISerializer& s, const std::string& name) {
  s.beginObject(name);
  m_blockchain.serialize(s);
  s.endObject();
  return s;
}

}
