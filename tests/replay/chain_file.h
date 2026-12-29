// The chain exactly as the daemon keeps it on disk (chain.data and idx.data), opened for reading only.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/Difficulty.h"
#include "Serialization/SerializationOverloads.h"

namespace replay {

// The same fields in the same order as Blockchain::TransactionEntry and Blockchain::BlockEntry, which are private.
struct StoredTransaction {
  CryptoNote::Transaction tx;
  std::vector<uint32_t> globalIndexes;

  void serialize(CryptoNote::ISerializer& s) {
    s(tx, "tx");
    s(globalIndexes, "indexes");
  }
};

struct StoredBlock {
  CryptoNote::Block block;
  uint32_t height = 0;
  uint64_t cumulativeSize = 0;
  CryptoNote::difficulty_type cumulativeDifficulty = 0;
  uint64_t generatedCoins = 0;
  std::vector<StoredTransaction> transactions;

  void serialize(CryptoNote::ISerializer& s) {
    s(block, "block");
    s(height, "height");
    s(cumulativeSize, "block_cumulative_size");
    s(cumulativeDifficulty, "cumulative_difficulty");
    s(generatedCoins, "already_generated_coins");
    s(transactions, "transactions");
  }
};

class ChainFile {
public:
  explicit ChainFile(const std::filesystem::path& folder) {
    std::ifstream index(folder / "idx.data", std::ios::binary);
    uint64_t count = 0;
    if (!index.read(reinterpret_cast<char*>(&count), sizeof count)) {
      throw std::runtime_error("cannot read idx.data in " + folder.string());
    }
    if (count > (std::filesystem::file_size(folder / "idx.data") - sizeof count) / sizeof(uint32_t)) {
      throw std::runtime_error("idx.data is shorter than the number of blocks it promises");
    }

    std::vector<uint32_t> sizes(count);
    index.read(reinterpret_cast<char*>(sizes.data()), static_cast<std::streamsize>(count * sizeof(uint32_t)));
    m_offsets.reserve(count + 1);
    m_offsets.push_back(0);
    for (const uint32_t size : sizes) {
      m_offsets.push_back(m_offsets.back() + size);
    }

    if (m_offsets.back() > std::filesystem::file_size(folder / "chain.data")) {
      throw std::runtime_error("chain.data is shorter than idx.data says");
    }
    m_items.open(folder / "chain.data", std::ios::binary);
    if (!m_items) {
      throw std::runtime_error("cannot read chain.data in " + folder.string());
    }
  }

  uint32_t size() const { return static_cast<uint32_t>(m_offsets.size() - 1); }
  uint64_t bytes() const { return m_offsets.back(); }

  // Reads blocks [first, first + count) in one go; raw() gives them one by one until the next read().
  void read(uint32_t first, uint32_t count) {
    m_first = first;
    m_buffer.resize(m_offsets[first + count] - m_offsets[first]);
    m_items.seekg(static_cast<std::streamoff>(m_offsets[first]));
    if (!m_items.read(m_buffer.data(), static_cast<std::streamsize>(m_buffer.size()))) {
      throw std::runtime_error("chain.data cannot be read at block " + std::to_string(first));
    }
  }

  std::span<const char> raw(uint32_t height) const {
    const uint64_t begin = m_offsets[height] - m_offsets[m_first];
    return {m_buffer.data() + begin, static_cast<size_t>(m_offsets[height + 1] - m_offsets[height])};
  }

private:
  std::ifstream m_items;
  std::vector<uint64_t> m_offsets;
  std::vector<char> m_buffer;
  uint32_t m_first = 0;
};

inline StoredBlock parseBlock(std::span<const char> raw) {
  StoredBlock block;
  Common::MemoryInputStream stream(raw.data(), raw.size());
  CryptoNote::BinaryInputStreamSerializer serializer(stream);
  block.serialize(serializer);
  if (!stream.endOfStream()) {
    throw std::runtime_error("bytes are left after the block");
  }
  return block;
}

inline CryptoNote::BinaryArray writeBlock(StoredBlock& block) {
  CryptoNote::BinaryArray blob;
  Common::VectorOutputStream stream(blob);
  CryptoNote::BinaryOutputStreamSerializer serializer(stream);
  block.serialize(serializer);
  return blob;
}

}  // namespace replay
