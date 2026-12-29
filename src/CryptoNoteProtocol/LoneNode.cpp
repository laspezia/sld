#include "LoneNode.h"

#include <algorithm>
#include <fstream>

namespace CryptoNote {

LoneNode::LoneNode(LoneNodeRules rules) : m_rules(std::move(rules)) {
  std::ifstream(file()) >> m_leftAt;
}

void LoneNode::look(size_t neighbours, uint32_t blocks, uint64_t hashrate, uint64_t least, Clock::time_point now) {
  if (m_isLeaving) {
    return;
  }
  if (neighbours != 0) {
    m_aloneSince.reset();
    if (m_leftAt != 0) {
      m_leftAt = 0;
      std::error_code ignore;
      std::filesystem::remove(file(), ignore);
    }
    return;
  }
  if (!m_aloneSince) {
    m_aloneSince = now;
  }
  // Once, until there are neighbours or new blocks. The network may really be that small and this node the last one that has the chain:
  // it must not eat it up a hundred blocks at a time.
  if (now - *m_aloneSince < m_rules.patience || hashrate >= least || blocks <= m_leftAt) {
    return;
  }
  const uint32_t count = std::min(m_rules.droppable(), parameters::LONE_NODE_ROLLBACK);
  if (count == 0) {
    return;
  }
  m_isLeaving = true;
  m_leftAt = blocks - std::min(blocks, count);
  std::ofstream(file()) << m_leftAt;
  m_rules.leave(count);
}

}
