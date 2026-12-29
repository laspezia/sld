// The blocks of the chain as if they all were in memory. The last used ones really are.
#pragma once

#include <algorithm>
#include <cstdint>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>

#include "ChainStore.h"
#include "Common/MemoryInputStream.h"
#include "Common/VectorOutputStream.h"
#include "Serialization/BinaryInputStreamSerializer.h"
#include "Serialization/BinaryOutputStreamSerializer.h"

namespace CryptoNote {

template <typename Entry>
class StoredBlocks {
public:
  static constexpr size_t KEPT = 2048;

  void attach(ChainStore& store) {
    m_store = &store;
    m_recent.clear();
    m_places.clear();
  }

  uint64_t size() const { return m_store == nullptr ? 0 : m_store->blockCount(); }
  bool empty() const { return size() == 0; }

  // The reference lives until KEPT other blocks have been asked for.
  const Entry& operator[](uint64_t height) {
    const auto place = m_places.find(static_cast<uint32_t>(height));
    if (place != m_places.end()) {
      m_recent.splice(m_recent.end(), m_recent, place->second);
      return place->second->second;
    }
    return keep(static_cast<uint32_t>(height), parse(m_store->blockData(static_cast<uint32_t>(height))));
  }

  // These blocks in a row are going to be asked for one after another
  void load(uint64_t first, uint64_t count) {
    count = std::min<uint64_t>({count, KEPT / 2, size() - std::min(first, size())});
    while (count != 0 && m_places.count(static_cast<uint32_t>(first)) != 0) {
      ++first;
      --count;
    }
    while (count != 0 && m_places.count(static_cast<uint32_t>(first + count - 1)) != 0) {
      --count;
    }
    if (count < 2) {
      return;
    }
    const std::vector<std::string> data = m_store->blocksData(static_cast<uint32_t>(first), static_cast<uint32_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
      const uint32_t height = static_cast<uint32_t>(first + i);
      if (m_places.count(height) == 0) {
        keep(height, parse(data[i]));
      }
    }
  }

  const Entry& back() { return (*this)[size() - 1]; }

  void push(const Crypto::Hash& hash, uint64_t timestamp, const Entry& entry) {
    const uint32_t height = m_store->blockCount();
    BinaryArray data;
    Common::VectorOutputStream stream(data);
    BinaryOutputStreamSerializer serializer(stream);
    const_cast<Entry&>(entry).serialize(serializer);
    m_store->pushBlock(hash, timestamp, static_cast<uint32_t>(entry.transactions.size()),
      {reinterpret_cast<const char*>(data.data()), data.size()});
    keep(height, entry);
  }

  void pop(uint64_t timestamp) {
    m_store->popBlock(timestamp);
    const auto place = m_places.find(m_store->blockCount());
    if (place != m_places.end()) {
      m_recent.erase(place->second);
      m_places.erase(place);
    }
  }

  static Entry parse(std::string_view data, size_t* used = nullptr) {
    Entry entry;
    Common::MemoryInputStream stream(data.data(), data.size());
    BinaryInputStreamSerializer serializer(stream);
    entry.serialize(serializer);
    if (used != nullptr) {
      *used = stream.getPosition();
    } else if (!stream.endOfStream()) {
      throw std::runtime_error("The file with blocks is damaged: a block is longer than it should be");
    }
    return entry;
  }

private:
  using Recent = std::list<std::pair<uint32_t, Entry>>;

  const Entry& keep(uint32_t height, Entry entry) {
    if (m_recent.size() == KEPT) {
      m_places.erase(m_recent.front().first);
      m_recent.pop_front();
    }
    m_recent.emplace_back(height, std::move(entry));
    m_places[height] = std::prev(m_recent.end());
    return m_recent.back().second;
  }

  ChainStore* m_store = nullptr;
  Recent m_recent;  // the last used one at the end
  std::unordered_map<uint32_t, typename Recent::iterator> m_places;
};

}
