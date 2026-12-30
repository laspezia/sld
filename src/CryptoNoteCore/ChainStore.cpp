#include "ChainStore.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace CryptoNote {

namespace {

// Tables of the index
constexpr char STATE = 'V';           // one record: format, blocks, transactions, end of the last block, end of the part being imported
constexpr char BLOCKS = 'B';          // height -> BlockRecord
constexpr char BLOCK_HEIGHTS = 'H';   // hash -> height
constexpr char TIMES = 'S';           // timestamp, height -> nothing
constexpr char TRANSACTIONS = 'T';    // hash -> position
constexpr char PAYMENTS = 'P';        // payment id, transaction hash -> nothing
constexpr char SPENT = 'K';           // key image -> nothing
constexpr char OUTPUT_COUNTS = 'N';   // amount -> count
constexpr char OUTPUTS = 'O';         // amount, index -> position
constexpr char MULTISIGNATURE_COUNTS = 'm';
constexpr char MULTISIGNATURES = 'M';  // amount, index -> position, used

constexpr uint32_t FORMAT = 1;

constexpr size_t COMMIT_BYTES = 96 * 1024 * 1024;
constexpr auto COMMIT_TIME = std::chrono::seconds(5);

// Keys are compared as bytes, so numbers in them are big-endian. Values are little-endian.
template <typename T>
void appendBig(std::string& out, T value) {
  for (int shift = static_cast<int>(sizeof(T)) * 8 - 8; shift >= 0; shift -= 8) {
    out += static_cast<char>(value >> shift);
  }
}

template <typename T>
void appendLittle(std::string& out, T value) {
  for (size_t i = 0; i < sizeof(T); ++i) {
    out += static_cast<char>(value >> 8 * i);
  }
}

template <typename T>
void appendRaw(std::string& out, const T& value) {
  static_assert(std::is_trivially_copyable_v<T> && sizeof(T) == 32);
  out.append(reinterpret_cast<const char*>(&value), sizeof value);
}

class Reader {
public:
  explicit Reader(std::string_view data) : m_data(data) {}

  template <typename T>
  T little() {
    const std::string_view bytes = take(sizeof(T));
    T value = 0;
    for (size_t i = 0; i < sizeof(T); ++i) {
      value |= static_cast<T>(static_cast<T>(static_cast<uint8_t>(bytes[i])) << 8 * i);
    }
    return value;
  }

  template <typename T>
  T big() {
    const std::string_view bytes = take(sizeof(T));
    T value = 0;
    for (const char byte : bytes) {
      value = static_cast<T>(value << 8 | static_cast<uint8_t>(byte));
    }
    return value;
  }

  Crypto::Hash hash() {
    Crypto::Hash value;
    std::memcpy(&value, take(sizeof value).data(), sizeof value);
    return value;
  }

private:
  std::string_view take(size_t bytes) {
    if (m_data.size() < bytes) {
      throw std::runtime_error("The index of the chain is damaged: a record is too short");
    }
    const std::string_view taken = m_data.substr(0, bytes);
    m_data.remove_prefix(bytes);
    return taken;
  }

  std::string_view m_data;
};

template <typename... Parts>
std::string key(char table, const Parts&... parts) {
  std::string result(1, table);
  const auto append = [&result](const auto& part) {
    if constexpr (std::is_integral_v<std::decay_t<decltype(part)>>) {
      appendBig(result, part);
    } else {
      appendRaw(result, part);
    }
  };
  (append(parts), ...);
  return result;
}

std::string pack(const TransactionPosition& position) {
  std::string value;
  appendLittle(value, position.block);
  appendLittle(value, position.transaction);
  return value;
}

std::string pack(const OutputPosition& position) {
  std::string value = pack(position.transaction);
  appendLittle(value, position.output);
  return value;
}

TransactionPosition readTransaction(Reader& reader) {
  const uint32_t block = reader.little<uint32_t>();
  return {block, reader.little<uint16_t>()};
}

OutputPosition readOutput(Reader& reader) {
  const TransactionPosition transaction = readTransaction(reader);
  return {transaction, reader.little<uint16_t>()};
}

[[noreturn]] void damaged(const std::string& what) { throw std::runtime_error("The index of the chain is damaged: " + what); }

}

struct ChainStore::BlockRecord {
  Crypto::Hash hash;
  uint64_t offset;
  uint32_t bytes;
  uint64_t transactions;

  std::string pack() const {
    std::string value;
    appendRaw(value, hash);
    appendLittle(value, offset);
    appendLittle(value, bytes);
    appendLittle(value, transactions);
    return value;
  }

  static BlockRecord read(std::string_view value) {
    Reader reader(value);
    BlockRecord record;
    record.hash = reader.hash();
    record.offset = reader.little<uint64_t>();
    record.bytes = reader.little<uint32_t>();
    record.transactions = reader.little<uint64_t>();
    return record;
  }
};

ChainStore::ChainStore(const std::filesystem::path& folder, const std::string& blocksFileName) :
  m_folder(folder), m_blocks(folder / blocksFileName), m_index(folder / "index") {
  if (const auto state = m_index.get(key(STATE))) {
    Reader reader(*state);
    if (reader.little<uint32_t>() != FORMAT) {
      throw std::runtime_error("The index of the chain has been made by another version: delete the folder 'index', it will be made again");
    }
    m_blockCount = reader.little<uint32_t>();
    m_transactionCount = reader.little<uint64_t>();
    m_end = m_freeFrom = reader.little<uint64_t>();
    m_importEnd = reader.little<uint64_t>();
    if (m_blocks.size() < m_end) {
      throw std::runtime_error("The file with blocks is shorter than the index says");
    }
  }
}

ChainStore::~ChainStore() = default;

// ---- blocks

ChainStore::BlockRecord ChainStore::blockRecord(uint32_t height) const {
  const auto value = height < m_blockCount ? m_index.get(key(BLOCKS, height)) : std::nullopt;
  if (!value) {
    throw std::out_of_range("There is no block " + std::to_string(height) + " in the chain");
  }
  return BlockRecord::read(*value);
}

void ChainStore::pushBlock(const Crypto::Hash& hash, uint64_t timestamp, uint32_t transactions, std::string_view data) {
  const uint64_t offset = std::max(m_end, m_freeFrom);
  m_blocks.write(offset, data);
  adoptBlock(hash, timestamp, transactions, offset, static_cast<uint32_t>(data.size()));
}

void ChainStore::adoptBlock(const Crypto::Hash& hash, uint64_t timestamp, uint32_t transactions, uint64_t offset, uint32_t bytes) {
  const uint32_t height = m_blockCount;
  m_transactionCount += transactions;
  m_index.put(key(BLOCKS, height), BlockRecord{hash, offset, bytes, m_transactionCount}.pack());
  std::string value;
  appendLittle(value, height);
  m_index.put(key(BLOCK_HEIGHTS, hash), std::move(value));
  m_index.put(key(TIMES, timestamp, height), {});
  ++m_blockCount;
  m_end = offset + bytes;
  m_freeFrom = std::max(m_freeFrom, m_end);
}

void ChainStore::popBlock(uint64_t timestamp) {
  const uint32_t height = m_blockCount - 1;
  const BlockRecord record = blockRecord(height);
  m_index.erase(key(BLOCKS, height));
  m_index.erase(key(BLOCK_HEIGHTS, record.hash));
  m_index.erase(key(TIMES, timestamp, height));
  --m_blockCount;
  if (m_blockCount == 0) {
    m_transactionCount = 0;
    m_end = 0;
  } else {
    const BlockRecord last = blockRecord(m_blockCount - 1);
    m_transactionCount = last.transactions;
    m_end = last.offset + last.bytes;
  }
}

std::string ChainStore::blockData(uint32_t height) const {
  const BlockRecord record = blockRecord(height);
  return m_blocks.read(record.offset, record.bytes);
}

std::vector<std::string> ChainStore::blocksData(uint32_t first, uint32_t count) const {
  std::vector<BlockRecord> records;
  records.reserve(count);
  uint64_t begin = UINT64_MAX;
  uint64_t end = 0;
  uint64_t bytes = 0;
  if (count != 0) {
    m_index.visit(key(BLOCKS, first), key(static_cast<char>(BLOCKS + 1)), [&](std::string_view, std::string_view value) {
      const BlockRecord record = BlockRecord::read(value);
      records.push_back(record);
      begin = std::min(begin, record.offset);
      end = std::max(end, record.offset + record.bytes);
      bytes += record.bytes;
      return records.size() < count;
    });
  }
  if (records.size() != count) {
    throw std::out_of_range("There are no blocks after " + std::to_string(first + records.size()) + " in the chain");
  }

  std::vector<std::string> data;
  data.reserve(count);
  // Blocks that have been taken off may lie between them, a new block may have taken the place of an old one
  const bool isTogether = count > 1 && end - begin <= bytes + bytes / 4 && end - begin <= 64 * 1024 * 1024;
  const std::string whole = isTogether ? m_blocks.read(begin, static_cast<size_t>(end - begin)) : std::string();
  for (const BlockRecord& record : records) {
    data.push_back(isTogether ? whole.substr(static_cast<size_t>(record.offset - begin), record.bytes) : m_blocks.read(record.offset, record.bytes));
  }
  return data;
}

Crypto::Hash ChainStore::blockHash(uint32_t height) const { return blockRecord(height).hash; }

std::vector<Crypto::Hash> ChainStore::blockHashes(uint32_t height, uint32_t maxCount) const {
  std::vector<Crypto::Hash> hashes;
  if (height >= m_blockCount || maxCount == 0) {
    return hashes;
  }
  const uint32_t count = std::min(maxCount, m_blockCount - height);
  hashes.reserve(count);
  m_index.visit(key(BLOCKS, height), key(static_cast<char>(BLOCKS + 1)), [&](std::string_view, std::string_view value) {
    hashes.push_back(BlockRecord::read(value).hash);
    return hashes.size() < count;
  });
  if (hashes.size() != count) {
    damaged("blocks are missing");
  }
  return hashes;
}

std::optional<uint32_t> ChainStore::blockHeight(const Crypto::Hash& hash) const {
  const auto value = m_index.get(key(BLOCK_HEIGHTS, hash));
  return value ? std::optional<uint32_t>(Reader(*value).little<uint32_t>()) : std::nullopt;
}

std::optional<uint64_t> ChainStore::transactionCountAt(uint32_t height) const {
  return height < m_blockCount ? std::optional<uint64_t>(blockRecord(height).transactions) : std::nullopt;
}

uint32_t ChainStore::blocksByTime(uint64_t from, uint64_t to, uint32_t limit, std::vector<Crypto::Hash>& hashes) const {
  uint32_t found = 0;
  if (from > to) {
    return found;
  }
  std::vector<uint32_t> heights;
  const std::string end = to == UINT64_MAX ? key(static_cast<char>(TIMES + 1)) : key(TIMES, to + 1);
  m_index.visit(key(TIMES, from), end, [&](std::string_view name, std::string_view) {
    if (found++ < limit) {
      Reader reader(name.substr(1 + sizeof(uint64_t)));
      heights.push_back(reader.big<uint32_t>());
    }
    return true;
  });
  for (const uint32_t height : heights) {
    hashes.push_back(blockHash(height));
  }
  return found;
}

// ---- transactions

std::optional<TransactionPosition> ChainStore::transaction(const Crypto::Hash& hash) const {
  const auto value = m_index.get(key(TRANSACTIONS, hash));
  if (!value) {
    return std::nullopt;
  }
  Reader reader(*value);
  return readTransaction(reader);
}

bool ChainStore::addTransaction(const Crypto::Hash& hash, TransactionPosition position) {
  std::string name = key(TRANSACTIONS, hash);
  if (m_index.contains(name)) {
    return false;
  }
  m_index.put(std::move(name), pack(position));
  return true;
}

bool ChainStore::removeTransaction(const Crypto::Hash& hash) {
  std::string name = key(TRANSACTIONS, hash);
  if (!m_index.contains(name)) {
    return false;
  }
  m_index.erase(std::move(name));
  return true;
}

std::vector<Crypto::Hash> ChainStore::transactionsByPaymentId(const Crypto::Hash& paymentId) const {
  std::vector<Crypto::Hash> hashes;
  const std::string start = key(PAYMENTS, paymentId);
  m_index.visit(start, key(static_cast<char>(PAYMENTS + 1)), [&](std::string_view name, std::string_view) {
    if (!name.starts_with(start)) {
      return false;
    }
    hashes.push_back(Reader(name.substr(start.size())).hash());
    return true;
  });
  return hashes;
}

void ChainStore::addPaymentId(const Crypto::Hash& paymentId, const Crypto::Hash& transaction) {
  m_index.put(key(PAYMENTS, paymentId, transaction), {});
}

void ChainStore::removePaymentId(const Crypto::Hash& paymentId, const Crypto::Hash& transaction) {
  m_index.erase(key(PAYMENTS, paymentId, transaction));
}

// ---- coins

bool ChainStore::isSpent(const Crypto::KeyImage& image) const { return m_index.contains(key(SPENT, image)); }

bool ChainStore::addSpent(const Crypto::KeyImage& image) {
  std::string name = key(SPENT, image);
  if (m_index.contains(name)) {
    return false;
  }
  m_index.put(std::move(name), {});
  return true;
}

bool ChainStore::removeSpent(const Crypto::KeyImage& image) {
  std::string name = key(SPENT, image);
  if (!m_index.contains(name)) {
    return false;
  }
  m_index.erase(std::move(name));
  return true;
}

uint32_t ChainStore::count(char table, uint64_t amount) const {
  const auto value = m_index.get(key(table, amount));
  return value ? Reader(*value).little<uint32_t>() : 0;
}

uint32_t ChainStore::push(char counts, char table, uint64_t amount, std::string value) {
  const uint32_t index = count(counts, amount);
  m_index.put(key(table, amount, index), std::move(value));
  std::string next;
  appendLittle(next, index + 1);
  m_index.put(key(counts, amount), std::move(next));
  return index;
}

void ChainStore::pop(char counts, char table, uint64_t amount) {
  const uint32_t present = count(counts, amount);
  if (present == 0) {
    damaged("no output to take off");
  }
  m_index.erase(key(table, amount, present - 1));
  if (present == 1) {
    m_index.erase(key(counts, amount));
  } else {
    std::string next;
    appendLittle(next, present - 1);
    m_index.put(key(counts, amount), std::move(next));
  }
}

uint32_t ChainStore::outputCount(uint64_t amount) const { return count(OUTPUT_COUNTS, amount); }

std::optional<OutputPosition> ChainStore::output(uint64_t amount, uint32_t index) const {
  const auto value = m_index.get(key(OUTPUTS, amount, index));
  if (!value) {
    return std::nullopt;
  }
  Reader reader(*value);
  return readOutput(reader);
}

uint32_t ChainStore::pushOutput(uint64_t amount, const OutputPosition& position) {
  return push(OUTPUT_COUNTS, OUTPUTS, amount, pack(position));
}

void ChainStore::popOutput(uint64_t amount) { pop(OUTPUT_COUNTS, OUTPUTS, amount); }

std::vector<uint64_t> ChainStore::outputAmounts() const {
  std::vector<uint64_t> amounts;
  m_index.visit(key(OUTPUT_COUNTS), key(static_cast<char>(OUTPUT_COUNTS + 1)), [&](std::string_view name, std::string_view) {
    amounts.push_back(Reader(name.substr(1)).big<uint64_t>());
    return true;
  });
  return amounts;
}

uint32_t ChainStore::multisignatureCount(uint64_t amount) const { return count(MULTISIGNATURE_COUNTS, amount); }

std::optional<OutputPosition> ChainStore::multisignature(uint64_t amount, uint32_t index, bool& isUsed) const {
  const auto value = m_index.get(key(MULTISIGNATURES, amount, index));
  if (!value) {
    return std::nullopt;
  }
  Reader reader(*value);
  const OutputPosition position = readOutput(reader);
  isUsed = reader.little<uint8_t>() != 0;
  return position;
}

uint32_t ChainStore::pushMultisignature(uint64_t amount, const OutputPosition& position) {
  return push(MULTISIGNATURE_COUNTS, MULTISIGNATURES, amount, pack(position) + '\0');
}

void ChainStore::popMultisignature(uint64_t amount) { pop(MULTISIGNATURE_COUNTS, MULTISIGNATURES, amount); }

void ChainStore::useMultisignature(uint64_t amount, uint32_t index, bool isUsed) {
  bool wasUsed = false;
  const auto position = multisignature(amount, index, wasUsed);
  if (!position) {
    damaged("no output to mark");
  }
  m_index.put(key(MULTISIGNATURES, amount, index), pack(*position) + (isUsed ? '\1' : '\0'));
}

// ---- together

ChainStore::Together::Together(ChainStore& store) :
  m_store(store), m_blockCount(store.m_blockCount), m_transactionCount(store.m_transactionCount), m_end(store.m_end), m_freeFrom(store.m_freeFrom) {
  m_store.m_index.remember();
}

ChainStore::Together::~Together() {
  if (m_isKept) {
    return;
  }
  m_store.m_index.takeBack();
  m_store.m_blockCount = m_blockCount;
  m_store.m_transactionCount = m_transactionCount;
  m_store.m_end = m_end;
  // A block may have been written to the file, but nobody knows of it
  m_store.m_freeFrom = m_freeFrom;
}

void ChainStore::Together::keep() {
  m_store.m_index.forget();
  m_isKept = true;
}

// ---- disk

void ChainStore::commit() {
  std::string state;
  appendLittle(state, FORMAT);
  appendLittle(state, m_blockCount);
  appendLittle(state, m_transactionCount);
  appendLittle(state, m_end);
  appendLittle(state, m_importEnd);
  m_index.put(key(STATE), std::move(state));

  m_blocks.flush();
  m_index.commit();
  // Now the index on the disk knows nothing after the last block: the place of the taken off ones is free.
  m_freeFrom = m_end;
  m_committed = std::chrono::steady_clock::now();
}

void ChainStore::finishImport() {
  m_importEnd = 0;
  commit();
}

void ChainStore::commitIfTime() {
  if (m_index.pendingBytes() >= COMMIT_BYTES || std::chrono::steady_clock::now() - m_committed >= COMMIT_TIME) {
    commit();
  }
}

}
