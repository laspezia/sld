// What a wallet remembers about the chain: little, but enough to follow the node through any reorganisation.
#include "check.h"
#include "check_log.h"

#include <algorithm>
#include <cstring>
#include <random>
#include <sstream>
#include <vector>

#include "Common/StdOutputStream.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteSerialization.h"
#include "CryptoNoteCore/Currency.h"
#include "CryptoNoteCore/TransactionExtra.h"
#include "Serialization/BinaryOutputStreamSerializer.h"
#include "Transfers/IBlockchainSynchronizer.h"
#include "Transfers/SynchronizationState.h"
#include "WalletLegacy/WalletUserTransactionsCache.h"

using namespace CryptoNote;

namespace {

std::mt19937 generator(20261229);

uint32_t random(uint32_t from, uint32_t to) { return std::uniform_int_distribution<uint32_t>(from, to)(generator); }

Crypto::Hash newHash() {
  static uint64_t number = 0;
  Crypto::Hash hash{};
  ++number;
  std::memcpy(&hash, &number, sizeof number);
  return hash;
}

using Chain = std::vector<Crypto::Hash>;

void grow(Chain& chain, uint32_t count) {
  while (count--) {
    chain.push_back(newHash());
  }
}

// The state together with the blocks its wallet has really processed.
struct Wallet {
  explicit Wallet(const Crypto::Hash& genesis) : state(genesis), processed{genesis} {}

  // One question to the node and its answer: a piece of its chain from the first block it knows of those named.
  void ask(const Chain& node, uint32_t limit) {
    const auto history = state.getShortHistory(static_cast<uint32_t>(node.size() - 1));
    uint32_t start = 0;
    for (const auto& hash : history) {
      const auto found = std::find(node.rbegin(), node.rend(), hash);
      if (found != node.rend()) {
        start = static_cast<uint32_t>(node.rend() - found) - 1;
        break;
      }
    }

    BlockchainInterval interval;
    interval.startHeight = start;
    interval.blocks.assign(node.begin() + start, node.begin() + std::min<size_t>(node.size(), size_t(start) + limit));
    const auto result = state.checkInterval(interval);
    if (result.detachRequired) {
      processed.resize(result.detachHeight);
      state.detach(result.detachHeight);
    }
    if (result.hasNewBlocks) {
      const uint32_t offset = result.newBlockHeight - interval.startHeight;
      processed.insert(processed.end(), interval.blocks.begin() + offset, interval.blocks.end());
      state.addBlocks(interval.blocks.data() + offset, result.newBlockHeight, static_cast<uint32_t>(interval.blocks.size()) - offset);
    }
  }

  bool follow(const Chain& node, uint32_t limit) {
    for (size_t i = 0; i < 20 + 3 * std::max(node.size(), processed.size()) / limit; ++i) {
      ask(node, limit);
      if (processed == node) {
        return state.getHeight() == node.size();
      }
    }
    return false;
  }

  void reopen() {
    std::stringstream file;
    state.save(file);
    SynchronizationState loaded(newHash());
    loaded.load(file);
    state = loaded;
  }

  SynchronizationState state;
  Chain processed;
};

}  // namespace

// The core never switches to a branch that parts from its own more than 18 blocks back.
TEST("a wallet follows the node through reorganisations") {
  struct { uint32_t depth; uint32_t growth; uint32_t limit; } const kinds[] = {
    {100, 400, 256},       // the node sends whole blocks: 256 at a time
    {4000, 30000, 10000},  // and only hashes for the time before the wallet was created
  };
  for (const auto& kind : kinds) {
    for (int round = 0; round < 10; ++round) {
      Chain node{newHash()};
      Wallet wallet(node[0]);
      for (int step = 0; step < 20; ++step) {
        const uint32_t depth = std::min(static_cast<uint32_t>(node.size()) - 1, random(0, kind.depth));
        node.resize(node.size() - depth);
        grow(node, depth + random(1, kind.growth));
        CHECK(wallet.follow(node, kind.limit));
        if (step % 2 == 0) {
          wallet.reopen();
        }
      }
    }
  }
}

TEST("a node that lags behind does not make the wallet forget anything") {
  Chain node{newHash()};
  grow(node, 70000);
  Wallet wallet(node[0]);
  CHECK(wallet.follow(node, 10000));

  for (const size_t height : {1, 999, 2000, 2001, 35123, 60000, 69999}) {
    const Chain young(node.begin(), node.begin() + height);
    for (int i = 0; i < 5; ++i) {
      wallet.ask(young, 256);
    }
    CHECK(wallet.processed == node);
    CHECK(wallet.state.getHeight() == node.size());
  }

  grow(node, 10);
  CHECK(wallet.follow(node, 1000));
}

TEST("a lagging node on another branch is noticed as soon as it can be") {
  Chain node{newHash()};
  grow(node, 50000);
  Wallet wallet(node[0]);
  CHECK(wallet.follow(node, 10000));

  Chain other(node.begin(), node.begin() + 20500);
  grow(other, 100);
  wallet.ask(other, 10000);  // there is no kept hash to compare with yet
  CHECK(wallet.processed == node);
  grow(other, 40000);
  CHECK(wallet.follow(other, 10000));
}

TEST("the state is small and is read back") {
  BlockHistory history(newHash());
  Chain last;
  for (uint32_t i = 1; i < 14400000; ++i) {
    const Crypto::Hash hash = newHash();
    history.append({&hash, 1});
    if (i >= 14400000 - BlockHistory::RECENT_COUNT) {
      last.push_back(hash);
    }
  }

  std::stringstream file;
  Common::StdOutputStream stream(file);
  BinaryOutputStreamSerializer serializer(stream);
  history.serialize(serializer);
  CHECK(file.str().size() < 600 * 1024);
  std::cout << "    14 400 000 blocks take " << file.str().size() / 1024 << " KB\n";

  SynchronizationState state(newHash());
  state.load(file);
  CHECK(state.getHeight() == 14400000);
  for (uint32_t i = 0; i < last.size(); ++i) {
    const uint32_t height = 14400000 - BlockHistory::RECENT_COUNT + i;
    CHECK(state.getKnownBlocks().find(height) != nullptr && *state.getKnownBlocks().find(height) == last[i]);
    CHECK(state.getKnownBlocks().heightOf(last[i]) == height);
  }
  CHECK(state.getKnownBlocks().find(2000) != nullptr && state.getKnownBlocks().find(2001) == nullptr);
  CHECK(state.getKnownBlocks().find(14400000) == nullptr);
}

TEST("a wallet saved by an old program is read and goes on") {
  Chain node{newHash()};
  grow(node, 45678);

  std::stringstream old;
  Common::StdOutputStream stream(old);
  BinaryOutputStreamSerializer serializer(stream);
  serializer.beginObject("state");
  size_t count = node.size();
  serializer.beginArray(count, "blockchain");
  for (auto& hash : node) {
    serializer(hash, "");
  }
  serializer.endArray();
  serializer.endObject();

  Wallet wallet(newHash());
  wallet.state.load(old);
  wallet.processed = node;
  CHECK(wallet.state.getHeight() == node.size());
  for (uint32_t height = 0; height < node.size(); ++height) {
    const Crypto::Hash* kept = wallet.state.getKnownBlocks().find(height);
    CHECK(kept == nullptr || *kept == node[height]);
  }

  node.resize(node.size() - 7);
  grow(node, 100);
  CHECK(wallet.follow(node, 1000));
}

TEST("a damaged list of blocks is refused") {
  SynchronizationState state(newHash());
  std::stringstream good;
  state.save(good);
  const std::string bytes = good.str();
  for (size_t length = 0; length < bytes.size(); ++length) {
    std::stringstream cut(bytes.substr(0, length));
    CHECK(check::throws([&] { state.load(cut); }));
  }
}

TEST("a node that skips blocks is not believed") {
  SynchronizationState state(newHash());
  BlockchainInterval interval;
  interval.startHeight = 5;
  interval.blocks.push_back(newHash());
  CHECK(check::throws([&] { state.checkInterval(interval); }));
}

TEST("a payment is listed once, whatever becomes of the chain") {
  const Currency currency = CurrencyBuilder(check::log()).testnet(true).currency();
  const Crypto::Hash paymentId = newHash();
  std::vector<uint8_t> extra;
  CHECK(createTxExtraWithPaymentId(Common::podToHex(paymentId), extra));
  WalletUserTransactionsCache cache;
  const auto payment = [&](uint64_t amount) {
    TransactionInformation info{};
    info.transactionHash = newHash();
    info.blockHeight = WALLET_LEGACY_UNCONFIRMED_TRANSACTION_HEIGHT;
    info.totalAmountIn = amount + 1;
    info.totalAmountOut = amount;
    info.extra = extra;
    info.paymentId = paymentId;
    return info;
  };
  const auto update = [&](TransactionInformation& info, uint32_t height) {
    info.blockHeight = height;
    cache.onTransactionUpdated(info, static_cast<int64_t>(info.totalAmountOut), {}, {}, currency);
  };
  const auto listed = [&] {
    std::vector<int64_t> amounts;
    const std::vector<Payments> payments = cache.getTransactionsByPaymentIds({paymentId});
    for (const WalletLegacyTransaction& transaction : payments[0].transactions) {
      amounts.push_back(transaction.totalAmount);
    }
    return amounts;
  };

  TransactionInformation first = payment(100);
  TransactionInformation second = payment(200);
  update(first, WALLET_LEGACY_UNCONFIRMED_TRANSACTION_HEIGHT);
  update(second, WALLET_LEGACY_UNCONFIRMED_TRANSACTION_HEIGHT);
  CHECK(listed().empty());
  // The later one gets into a block first
  update(second, 10);
  update(first, 11);
  CHECK((listed() == std::vector<int64_t>{100, 200}));
  update(first, 11);
  CHECK((listed() == std::vector<int64_t>{100, 200}));
  cache.onTransactionDeleted(first.transactionHash);
  CHECK((listed() == std::vector<int64_t>{200}));
  cache.onTransactionDeleted(second.transactionHash);
  CHECK(listed().empty());
  update(second, 12);
  update(first, 12);
  CHECK((listed() == std::vector<int64_t>{100, 200}));

  // A payment of ours: the change was too small and went to the miner, the chain tells how much it has really taken
  WalletLegacyTransfer transfer{"somebody", 50};
  const TransactionId own = cache.addNewTransaction(51, 1, "", {transfer}, 0, {});
  TransactionInformation ours = payment(98);
  ours.totalAmountIn = 101;
  cache.setTransactionHash(own, ours.transactionHash);
  const auto spent = [&](int64_t balance, uint32_t height) {
    ours.blockHeight = height;
    cache.onTransactionUpdated(ours, balance, {}, {}, currency);
    WalletLegacyTransaction result;
    CHECK(cache.getTransaction(own, result));
    return std::make_pair(result.totalAmount, result.fee);
  };
  CHECK(spent(-53, WALLET_LEGACY_UNCONFIRMED_TRANSACTION_HEIGHT) == std::make_pair(int64_t(-51), uint64_t(1)));
  CHECK(spent(-53, 13) == std::make_pair(int64_t(-53), uint64_t(3)));

  // Everything is read from the chain again
  CHECK(cache.getTransactionCount() == 3);
  cache.reset();
  CHECK(listed().empty() && cache.getTransactionCount() == 0);
  update(second, 12);
  CHECK((listed() == std::vector<int64_t>{200}) && cache.getTransactionCount() == 1);
}

int main() { return check::run(); }
