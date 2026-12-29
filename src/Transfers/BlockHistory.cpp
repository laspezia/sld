#include "BlockHistory.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "CryptoNoteCore/CryptoNoteSerialization.h"
#include "Serialization/SerializationOverloads.h"

namespace CryptoNote {

namespace {

const uint32_t FORMAT_VERSION = 1;

uint32_t anchorsFor(uint32_t size) {
  return size / BlockHistory::ANCHOR_STEP + (size % BlockHistory::ANCHOR_STEP != 0);
}

}

const Crypto::Hash* BlockHistory::find(uint32_t height) const {
  if (height >= m_size) {
    return nullptr;
  }
  if (height >= recentStart()) {
    return &m_recent[height - recentStart()];
  }
  return height % ANCHOR_STEP == 0 ? &m_anchors[height / ANCHOR_STEP] : nullptr;
}

std::optional<uint32_t> BlockHistory::heightOf(const Crypto::Hash& hash) const {
  // From the end: a caller usually asks about a block it has just been told of.
  const auto recent = std::find(m_recent.rbegin(), m_recent.rend(), hash);
  if (recent != m_recent.rend()) {
    return m_size - 1 - static_cast<uint32_t>(recent - m_recent.rbegin());
  }
  const auto anchor = std::find(m_anchors.begin(), m_anchors.end(), hash);
  if (anchor != m_anchors.end()) {
    return static_cast<uint32_t>(anchor - m_anchors.begin()) * ANCHOR_STEP;
  }
  return std::nullopt;
}

std::optional<uint32_t> BlockHistory::nearestKept(uint32_t height) const {
  if (m_size == 0) {
    return std::nullopt;
  }
  height = std::min(height, m_size - 1);
  return height >= recentStart() ? height : height - height % ANCHOR_STEP;
}

void BlockHistory::append(std::span<const Crypto::Hash> hashes) {
  if (hashes.size() > std::numeric_limits<uint32_t>::max() - m_size) {
    throw std::length_error("too many blocks");
  }

  for (const Crypto::Hash& hash : hashes) {
    if (m_size % ANCHOR_STEP == 0) {
      m_anchors.push_back(hash);
    }
    if (m_recent.size() == 2 * RECENT_COUNT) {
      m_recent.erase(m_recent.begin(), m_recent.end() - RECENT_COUNT);
    }
    m_recent.push_back(hash);
    ++m_size;
  }
}

void BlockHistory::truncate(uint32_t height) {
  if (height >= m_size) {
    return;
  }
  m_recent.resize(height > recentStart() ? height - recentStart() : 0);
  m_anchors.resize(anchorsFor(height));
  m_size = height;
}

void BlockHistory::serialize(ISerializer& s) {
  // It used to be a plain array of all the hashes, and it is never empty: there is always the first block. So zero
  // elements mean the new format. The old files are read here too and become small when the wallet is saved.
  size_t oldCount = 0;
  s.beginArray(oldCount, "blockchain");
  if (s.type() == ISerializer::INPUT && oldCount != 0) {
    clear();
    Crypto::Hash hash;
    while (oldCount--) {
      s(hash, "");
      append({&hash, 1});
    }
    s.endArray();
    return;
  }
  s.endArray();

  uint32_t version = FORMAT_VERSION;
  uint32_t step = ANCHOR_STEP;
  s(version, "version");
  if (version != FORMAT_VERSION) {
    throw std::runtime_error("the wallet has been saved by a newer program");
  }
  s(step, "step");
  s(m_size, "size");
  s(m_anchors, "anchors");

  if (s.type() == ISerializer::OUTPUT) {
    const size_t count = std::min<size_t>(m_recent.size(), RECENT_COUNT);
    std::vector<Crypto::Hash> recent(m_recent.end() - count, m_recent.end());
    s(recent, "recent");
  } else {
    s(m_recent, "recent");
    if (step != ANCHOR_STEP || m_anchors.size() != anchorsFor(m_size) || m_recent.size() > m_size || m_recent.size() > 2 * RECENT_COUNT) {
      throw std::runtime_error("the list of known blocks is damaged");
    }
  }
}

}
