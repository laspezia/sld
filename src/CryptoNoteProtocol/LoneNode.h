// What a node does without neighbours. The blocks it finds then are a branch of its own: nobody has seen them, and the longer it grows the
// less the node can leave it, for no branch is changed deeper than the confirmations.
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>

#include "CryptoNoteConfig.h"

namespace CryptoNote {

struct LoneNodeRules {
  std::filesystem::path folder;           // where it is remembered that the blocks have been thrown away
  std::function<uint32_t()> droppable;    // how many last blocks may be wrong: those above the checkpoints
  std::function<void(uint32_t)> leave;    // throw away so many last blocks and begin anew
  std::chrono::seconds patience{parameters::LONE_NODE_PATIENCE};
};

class LoneNode {
public:
  using Clock = std::chrono::steady_clock;

  explicit LoneNode(LoneNodeRules rules);

  // Is called now and then. Hashrates are those of the whole network by the difficulty of the next block
  void look(size_t neighbours, uint32_t blocks, uint64_t hashrate, uint64_t least, Clock::time_point now = Clock::now());

private:
  std::filesystem::path file() const { return m_rules.folder / "alone.data"; }

  LoneNodeRules m_rules;
  std::optional<Clock::time_point> m_aloneSince;
  uint32_t m_leftAt = 0;  // so many blocks were in the chain after the last time
  bool m_isLeaving = false;
};

}
