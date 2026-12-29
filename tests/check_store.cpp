// The chain on the disk: the same answers as from memory, nothing lost at a commit, nothing broken without one.
#include "check.h"

#include <cstring>
#include <filesystem>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "CryptoNoteCore/ChainStore.h"
#include "CryptoNoteCore/KeyValueStore.h"

using namespace CryptoNote;

namespace {

std::mt19937 generator(20261229);

uint32_t random(uint32_t from, uint32_t to) { return std::uniform_int_distribution<uint32_t>(from, to)(generator); }

template <typename T>
T fresh() {
  static uint32_t number = 0;
  T value{};
  ++number;
  // Spread over the whole table, as real hashes are
  const uint64_t mixed = number * 0x9E3779B97F4A7C15ull;
  std::memcpy(&value, &mixed, sizeof mixed);
  std::memcpy(reinterpret_cast<char*>(&value) + sizeof mixed, &number, sizeof number);
  return value;
}

class Folder {
public:
  explicit Folder(const char* name) : path(std::filesystem::temp_directory_path() / name) {
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~Folder() {
    std::error_code ignore;
    std::filesystem::remove_all(path, ignore);
  }
  const std::filesystem::path path;
};

struct Transaction {
  Crypto::Hash hash;
  std::vector<Crypto::KeyImage> spent;
  std::vector<uint64_t> outputs;
  Crypto::Hash paymentId;
};

struct Block {
  Crypto::Hash hash;
  uint64_t time;
  std::string data;
  std::vector<Transaction> transactions;
};

using Chain = std::vector<Block>;

Block newBlock(size_t height) {
  static const Crypto::Hash payments[] = {fresh<Crypto::Hash>(), fresh<Crypto::Hash>(), fresh<Crypto::Hash>()};
  Block block{fresh<Crypto::Hash>(), 1000 + height * 20 + random(0, 60), std::string(random(1, 3000), static_cast<char>('a' + height % 26)), {}};
  for (uint32_t i = random(1, 4); i-- > 0;) {
    Transaction tx{fresh<Crypto::Hash>(), {}, {}, payments[random(0, 2)]};
    for (uint32_t k = random(0, 3); k-- > 0;) {
      tx.spent.push_back(fresh<Crypto::KeyImage>());
    }
    for (uint32_t k = random(0, 4); k-- > 0;) {
      tx.outputs.push_back(uint64_t(1) << 8 * random(0, 7));
    }
    block.transactions.push_back(tx);
  }
  return block;
}

void push(ChainStore& store, const Block& block) {
  const uint32_t height = store.blockCount();
  for (uint16_t i = 0; i < block.transactions.size(); ++i) {
    const Transaction& tx = block.transactions[i];
    CHECK(store.addTransaction(tx.hash, {height, i}));
    CHECK(!store.addTransaction(tx.hash, {height, i}));
    for (const auto& image : tx.spent) {
      CHECK(store.addSpent(image) && !store.addSpent(image));
    }
    for (uint16_t k = 0; k < tx.outputs.size(); ++k) {
      store.pushOutput(tx.outputs[k], {{height, i}, k});
    }
    store.addPaymentId(tx.paymentId, tx.hash);
  }
  store.pushBlock(block.hash, block.time, static_cast<uint32_t>(block.transactions.size()), block.data);
}

void pop(ChainStore& store, const Block& block) {
  for (size_t i = block.transactions.size(); i-- > 0;) {
    const Transaction& tx = block.transactions[i];
    for (size_t k = tx.outputs.size(); k-- > 0;) {
      store.popOutput(tx.outputs[k]);
    }
    for (const auto& image : tx.spent) {
      CHECK(store.removeSpent(image) && !store.removeSpent(image));
    }
    store.removePaymentId(tx.paymentId, tx.hash);
    CHECK(store.removeTransaction(tx.hash));
  }
  store.popBlock(block.time);
}

bool same(const ChainStore& store, const Chain& chain) {
  uint64_t transactions = 0;
  std::map<uint64_t, std::vector<OutputPosition>> outputs;
  std::map<std::string, size_t> payments;
  bool ok = store.blockCount() == chain.size();
  for (uint32_t height = 0; ok && height < chain.size(); ++height) {
    const Block& block = chain[height];
    transactions += block.transactions.size();
    ok = store.blockHash(height) == block.hash && store.blockHeight(block.hash) == height && store.blockData(height) == block.data &&
      store.transactionCountAt(height) == transactions;
    for (uint16_t i = 0; ok && i < block.transactions.size(); ++i) {
      const Transaction& tx = block.transactions[i];
      ok = store.transaction(tx.hash) == TransactionPosition{height, i};
      ++payments[std::string(reinterpret_cast<const char*>(&tx.paymentId), 32)];
      for (const auto& image : tx.spent) {
        ok = ok && store.isSpent(image);
      }
      for (uint16_t k = 0; k < tx.outputs.size(); ++k) {
        outputs[tx.outputs[k]].push_back({{height, i}, k});
      }
    }
  }

  ok = ok && store.transactionCount() == transactions && !store.transactionCountAt(static_cast<uint32_t>(chain.size()));
  std::vector<uint64_t> amounts;
  for (const auto& [amount, positions] : outputs) {
    amounts.push_back(amount);
    ok = ok && store.outputCount(amount) == positions.size() && !store.output(amount, static_cast<uint32_t>(positions.size()));
    for (uint32_t i = 0; ok && i < positions.size(); ++i) {
      ok = store.output(amount, i) == positions[i];
    }
  }
  ok = ok && store.outputAmounts() == amounts;
  for (const auto& [id, count] : payments) {
    Crypto::Hash hash;
    std::memcpy(&hash, id.data(), sizeof hash);
    ok = ok && store.transactionsByPaymentId(hash).size() == count;
  }

  if (ok && !chain.empty()) {
    const uint32_t from = random(0, static_cast<uint32_t>(chain.size()) - 1);
    const auto hashes = store.blockHashes(from, 100);
    ok = hashes.size() == std::min<size_t>(100, chain.size() - from);
    for (size_t i = 0; ok && i < hashes.size(); ++i) {
      ok = hashes[i] == chain[from + i].hash;
    }
    const uint64_t begin = chain[from].time, end = begin + random(0, 500);
    std::vector<Crypto::Hash> found;
    size_t expected = 0;
    for (const Block& block : chain) {
      expected += block.time >= begin && block.time <= end;
    }
    ok = ok && store.blocksByTime(begin, end, 5, found) == expected && found.size() == std::min<size_t>(5, expected);
  }
  return ok;
}

}  // namespace

TEST("a table keeps what has been committed and sees what has not") {
  Folder folder("soldo-check-table");
  const auto list = [](const KeyValueStore& table, const char* from, const char* to) {
    std::string all;
    table.visit(from, to, [&](std::string_view key, std::string_view value) {
      all += std::string(key) + '=' + std::string(value) + ' ';
      return true;
    });
    return all;
  };
  {
    KeyValueStore table(folder.path / "t");
    for (const char* key : {"b", "d", "f"}) {
      table.put(key, "1");
    }
    table.commit();
    table.put("a", "2");
    table.put("d", "2");
    table.erase("f");
    table.put("g", "2");
    CHECK(list(table, "", "z") == "a=2 b=1 d=2 g=2 ");
    CHECK(list(table, "b", "g") == "b=1 d=2 ");
    CHECK(table.get("d") == "2" && !table.get("f") && !table.get("x"));
    table.erase("a");
    table.put("f", "3");
    CHECK(list(table, "", "z") == "b=1 d=2 f=3 g=2 ");
  }
  {
    KeyValueStore table(folder.path / "t");
    CHECK(list(table, "", "z") == "b=1 d=1 f=1 ");
    table.erase("b");
    table.commit();
  }
  KeyValueStore table(folder.path / "t");
  CHECK(list(table, "", "z") == "d=1 f=1 ");
}

TEST("the store answers as the memory does, whatever has been pushed, taken off and cut short") {
  Folder folder("soldo-check-store");
  Chain chain;
  Chain committed;
  auto store = std::make_unique<ChainStore>(folder.path, "chain.data");
  for (int step = 0; step < 400; ++step) {
    const uint32_t action = random(0, 99);
    if (action < 60 || chain.empty()) {
      for (uint32_t i = random(1, 6); i-- > 0;) {
        chain.push_back(newBlock(chain.size()));
        push(*store, chain.back());
      }
    } else if (action < 80) {
      for (uint32_t i = std::min<uint32_t>(random(1, 10), static_cast<uint32_t>(chain.size())); i-- > 0;) {
        pop(*store, chain.back());
        chain.pop_back();
      }
    } else if (action < 92) {
      store->commit();
      committed = chain;
    } else {
      // The power goes off: nothing after the last commit survives, everything before it does.
      store.reset();
      store = std::make_unique<ChainStore>(folder.path, "chain.data");
      chain = committed;
      CHECK(same(*store, chain));
    }
    if (step % 20 == 0) {
      CHECK(same(*store, chain));
    }
  }
  CHECK(same(*store, chain));
  store->commit();
  CHECK(store->fileEnd() <= store->fileSize());
}

TEST("the place of the blocks taken off is used again, but not before the index forgets them") {
  Folder folder("soldo-check-place");
  ChainStore store(folder.path, "chain.data");
  Chain chain;
  for (int i = 0; i < 10; ++i) {
    chain.push_back(newBlock(i));
    push(store, chain.back());
  }
  store.commit();
  const uint64_t size = store.fileSize();
  for (int i = 0; i < 5; ++i) {
    pop(store, chain.back());
    chain.pop_back();
  }
  const Block next = newBlock(5);
  push(store, next);
  CHECK(store.fileSize() == size + next.data.size());  // after the old ones: the index on the disk still points at them
  pop(store, next);
  store.commit();
  push(store, next);
  CHECK(store.fileSize() == size + next.data.size());  // now over them
  chain.push_back(next);
  CHECK(same(store, chain));
}

TEST("multisignature outputs are numbered and marked") {
  Folder folder("soldo-check-multisignature");
  ChainStore store(folder.path, "chain.data");
  bool used = true;
  CHECK(!store.multisignature(5, 0, used));
  CHECK(store.pushMultisignature(5, {{1, 2}, 3}) == 0 && store.pushMultisignature(5, {{4, 5}, 6}) == 1);
  CHECK(store.multisignature(5, 1, used) == OutputPosition({{4, 5}, 6}) && !used);
  store.useMultisignature(5, 1, true);
  CHECK(store.multisignature(5, 1, used) == OutputPosition({{4, 5}, 6}) && used);
  store.useMultisignature(5, 1, false);
  CHECK(store.multisignature(5, 1, used) && !used);
  store.popMultisignature(5);
  CHECK(store.multisignatureCount(5) == 1 && !store.multisignature(5, 1, used));
  CHECK(check::throws([&] { store.useMultisignature(5, 1, true); }));
}

int main() { return check::run(); }
