// Rules of the coin that do not need a chain: deposits, reward, duplicate ring members, the reorganisation window.
#include "check.h"

#include <limits>
#include <sstream>

#include "Common/StringTools.h"
#include "CryptoNoteCore/Checkpoints.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/Currency.h"
#include "Logging/LoggerGroup.h"

using namespace CryptoNote;

namespace {

Logging::LoggerGroup silent;

Currency coin(uint32_t fork = parameters::FORK_HEIGHT) {
  return CurrencyBuilder(silent).forkHeight(fork).currency();
}

Transaction spending(std::vector<uint32_t> offsets) {
  KeyInput input;
  input.amount = 100;
  input.outputIndexes = std::move(offsets);
  Transaction tx;
  tx.version = TRANSACTION_VERSION_1;
  tx.inputs.push_back(input);
  return tx;
}

}  // namespace

TEST("deposits are switched off, not undefined") {
  const Currency currency = coin();
  CHECK(!currency.depositsEnabled());
  CHECK(currency.depositMinTerm() == 0 && currency.depositMaxTerm() == 0);
  CHECK(currency.calculateInterest(1000000, 1) == 0);
  CHECK(currency.calculateInterest(1000000, std::numeric_limits<uint32_t>::max()) == 0);

  MultisignatureInput input;
  input.amount = 500;
  input.signatureCount = 1;
  input.outputIndex = 0;
  input.term = 7;
  Transaction tx;
  tx.version = TRANSACTION_VERSION_2;
  tx.inputs.push_back(input);
  CHECK(currency.getTransactionAllInputsAmount(tx) == 500);
  CHECK(hasDepositTerm(tx));
  std::get<MultisignatureInput>(tx.inputs[0]).term = 0;
  CHECK(!hasDepositTerm(tx));
}

TEST("miner reward: the old check stays below the fork, the exact one starts at it") {
  const Currency currency = coin(1000);
  const uint64_t fee = 5;
  const uint64_t reward = 100 + fee;  // getBlockReward() has already added the fee
  CHECK(currency.isMinerRewardValid(reward, reward, fee, 999));
  CHECK(currency.isMinerRewardValid(reward + fee, reward, fee, 999));
  CHECK(!currency.isMinerRewardValid(reward + fee + 1, reward, fee, 999));
  CHECK(!currency.isMinerRewardValid(reward - 1, reward, fee, 999));

  CHECK(currency.isMinerRewardValid(reward, reward, fee, 1000));
  CHECK(!currency.isMinerRewardValid(reward + 1, reward, fee, 1000));
  CHECK(!currency.isMinerRewardValid(reward + fee, reward, fee, 1000));
  CHECK(!currency.isMinerRewardValid(reward - 1, reward, fee, 1000));
}

TEST("a ring may not name the same output twice") {
  CHECK(!hasDuplicateRingMembers(spending({0})));
  CHECK(!hasDuplicateRingMembers(spending({0, 1, 5})));
  CHECK(hasDuplicateRingMembers(spending({0, 0})));
  CHECK(hasDuplicateRingMembers(spending({7, 3, 0, 2})));
}

TEST("the fork changes everything at one height") {
  const Currency live = CurrencyBuilder(silent).currency();
  constexpr uint32_t FORK = parameters::FORK_HEIGHT;
  CHECK(FORK == 14500000);  // named by the owner of the coin and told to everybody
  CHECK(!live.forkedAt(FORK - 1) && live.forkedAt(FORK));
  CHECK(live.difficultyTargetAt(FORK - 1) == 20 && live.difficultyTargetAt(FORK) == 120);
  CHECK(live.minedMoneyUnlockWindowAt(FORK - 1) == 18 && live.minedMoneyUnlockWindowAt(FORK) == 12);
  CHECK(live.leastHashrateAt(FORK - 1) == 1000 && live.leastHashrateAt(FORK) == 4000);

  // As many coins in the same time, whatever the lottery gives
  constexpr uint64_t COINS = UINT64_C(280000000000000);
  bool isLucky = false;
  for (uint32_t i = 0; i < 300; ++i) {
    Crypto::Hash previous;
    Crypto::cn_fast_hash(&i, sizeof i, previous);
    uint64_t before = 0;
    uint64_t after = 0;
    int64_t emission = 0;
    CHECK(live.getBlockReward(0, 1000, COINS, 0, FORK - 1, before, emission, previous));
    CHECK(live.getBlockReward(0, 1000, COINS, 0, FORK, after, emission, previous));
    CHECK(before >= 1000000 && after == before * 6);
    isLucky |= before > 1000000;
  }
  CHECK(isLucky);
}

TEST("a prize is a hundred ordinary rewards or more, whatever a block gave then") {
  const Currency currency = coin();
  // The lottery counts equal digits among seven of the hash of the block before
  const auto reward = [&](uint32_t height, size_t equal, uint64_t fee) {
    std::string text(64, '0');
    for (size_t i = 0; i < 7; ++i) {
      text[6 * (i + 1)] = i < equal ? 'a' : static_cast<char>('0' + i);
    }
    Crypto::Hash hash;
    CHECK(Common::podFromHex(text, hash));
    uint64_t sum = 0;
    int64_t emission = 0;
    CHECK(currency.getBlockReward(0, 0, 0, fee, height, sum, emission, hash));
    return sum;
  };
  for (const uint32_t height : {2u, 1001u, 1002u, 740621u, 740622u, 14499999u, 14500000u, 20000000u}) {
    for (size_t equal = 1; equal <= 7; ++equal) {
      for (const uint64_t fee : {UINT64_C(0), UINT64_C(5000000)}) {
        CHECK(currency.isPrize(height, reward(height, equal, fee)) == (equal >= 4));
      }
    }
  }
  CHECK(reward(14499999, 1, 0) == 1000000 && reward(14499999, 4, 0) == 100000000);
  CHECK(reward(14500000, 1, 0) == 6000000 && reward(14500000, 4, 0) == 600000000);
  // What the maker of the coin took
  CHECK(!currency.isPrize(1, reward(1, 1, 0)));
}

TEST("the money is shown in the new scale, a hundred for one of old") {
  const Currency live = CurrencyBuilder(silent).currency();
  CHECK(live.coin() == 1000000 && live.coin() * 100 == parameters::COIN);
  CHECK(live.formatAmount(live.defaultDustThreshold()) == "0.010000");
  CHECK(live.formatAmount(parameters::COIN) == "100.000000");
  CHECK(live.formatAmount(UINT64_C(1)) == "0.000001");
  CHECK(live.formatAmount(int64_t(-6000000)) == "-6.000000");
  uint64_t amount = 0;
  CHECK(live.parseAmount("100", amount) && amount == parameters::COIN);
  CHECK(live.parseAmount("0.000001", amount) && amount == 1);
  CHECK(live.parseAmount("6.00000000", amount) && amount == 6000000);
  CHECK(!live.parseAmount("0.0000001", amount));
}

TEST("checkpoints are read from a file, a wrong one is refused") {
  const std::string a(64, 'a');
  const std::string b(64, 'b');
  const auto read = [&](const std::string& text) {
    Checkpoints points(silent);
    points.add_checkpoint(100, a);
    std::istringstream file(text);
    const size_t added = points.read(file);
    return std::make_pair(added, points.points().rbegin()->first);
  };
  const auto isWrong = [&](const std::string& text) {
    try {
      read(text);
      return false;
    } catch (const std::runtime_error&) {
      return true;
    }
  };
  CHECK(read("") == std::make_pair(size_t(0), 100u));
  CHECK(read("# remark\r\n\r\n  200 " + b + " # and one more\r\n100 " + a + "\n300\t" + a) == std::make_pair(size_t(2), 300u));
  CHECK(isWrong("100 " + b));
  CHECK(isWrong("200 " + a + "\n200 " + b));
  CHECK(isWrong("200"));
  CHECK(isWrong("200 " + a.substr(1)));
  CHECK(isWrong("200 " + a + "a"));
  CHECK(isWrong("200 " + a + " 300 " + b));
  CHECK(isWrong("-200 " + a) && isWrong("0 " + a) && isWrong("5000000000 " + a) && isWrong("20x " + a) && isWrong(a + " 200"));
}

TEST("the reorganisation window works on a young chain") {
  Checkpoints none(silent);
  CHECK(none.is_alternative_block_allowed(5, 3, 18));
  CHECK(none.is_alternative_block_allowed(18, 1, 18));
  CHECK(!none.is_alternative_block_allowed(5, 0, 18));
  CHECK(none.is_alternative_block_allowed(1018, 1000, 18));
  CHECK(!none.is_alternative_block_allowed(1019, 1000, 18));
  CHECK(none.is_alternative_block_allowed(1012, 1000, 12) && !none.is_alternative_block_allowed(1013, 1000, 12));

  // A chain of a hundred blocks ends at the height 99: the checkpoint is still ahead, and another branch may lead to it
  Checkpoints one(silent);
  CHECK(one.add_checkpoint(100, std::string(64, 'a')));
  CHECK(one.is_alternative_block_allowed(100, 99, 12) && one.is_alternative_block_allowed(100, 90, 12) && one.is_alternative_block_allowed(100, 100, 12));
  CHECK(!one.is_alternative_block_allowed(101, 100, 12) && !one.is_alternative_block_allowed(101, 99, 12));
  CHECK(one.is_alternative_block_allowed(102, 101, 12));
}

int main() {
  return check::run();
}
