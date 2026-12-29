// Which blocks a wallet has already seen.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "crypto/hash.h"

namespace CryptoNote {

class ISerializer;

// The number of the blocks and the hashes of some of them: the last ones and every ANCHOR_STEP-th one.
//
// A wallet needs hashes only to notice that the node has switched to another branch and to find the place where the
// branches part. The core never reorganises deeper than 18 blocks, the anchors are for a node that lags behind
// or follows another chain. All the hashes together would be 32 bytes per block: 460 MB in every empty wallet.
class BlockHistory {
public:
  static constexpr uint32_t RECENT_COUNT = 10000;
  static constexpr uint32_t ANCHOR_STEP = 2000;

  BlockHistory() = default;
  explicit BlockHistory(const Crypto::Hash& genesis) { append({&genesis, 1}); }

  uint32_t size() const { return m_size; }
  bool empty() const { return m_size == 0; }

  // nullptr: there is no such block or its hash is not kept
  const Crypto::Hash* find(uint32_t height) const;
  // Only among the kept ones
  std::optional<uint32_t> heightOf(const Crypto::Hash& hash) const;
  // The greatest height with a kept hash that is not above the given one
  std::optional<uint32_t> nearestKept(uint32_t height) const;

  void append(std::span<const Crypto::Hash> hashes);
  // Leaves the blocks below the height
  void truncate(uint32_t height);
  void clear() { *this = {}; }

  void serialize(ISerializer& s);

private:
  uint32_t recentStart() const { return m_size - static_cast<uint32_t>(m_recent.size()); }

  uint32_t m_size = 0;
  std::vector<Crypto::Hash> m_anchors;  // 0, ANCHOR_STEP, 2 * ANCHOR_STEP ... without gaps
  std::vector<Crypto::Hash> m_recent;   // the last blocks without gaps, up to 2 * RECENT_COUNT
};

}
