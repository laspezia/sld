// Rules of the coin that do not need a chain: deposits, reward, duplicate ring members, the reorganisation window.
#include "check.h"

#include <limits>
#include <sstream>

#include "CryptoNoteCore/Checkpoints.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/Currency.h"
#include "Logging/LoggerGroup.h"

using namespace CryptoNote;

namespace {

Logging::LoggerGroup silent;

Currency coin(uint32_t strictFrom = parameters::STRICT_RULES_HEIGHT) {
  return CurrencyBuilder(silent).strictRulesHeight(strictFrom).currency();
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

TEST("miner reward: the old check stays below the height, the exact one starts at it") {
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

TEST("strict rules are not scheduled until the owner sets the height") {
  CHECK(!coin().strictRulesAt(std::numeric_limits<uint32_t>::max() - 1));
  CHECK(coin(10).strictRulesAt(10));
  CHECK(!coin(10).strictRulesAt(9));
}

TEST("a ring may not name the same output twice") {
  CHECK(!hasDuplicateRingMembers(spending({0})));
  CHECK(!hasDuplicateRingMembers(spending({0, 1, 5})));
  CHECK(hasDuplicateRingMembers(spending({0, 0})));
  CHECK(hasDuplicateRingMembers(spending({7, 3, 0, 2})));
}

TEST("the rule of the most work starts at its height") {
  const Currency live = CurrencyBuilder(silent).currency();
  CHECK(!live.mostWorkAt(parameters::MOST_WORK_HEIGHT - 1) && live.mostWorkAt(parameters::MOST_WORK_HEIGHT));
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
  CHECK(none.is_alternative_block_allowed(5, 3));
  CHECK(none.is_alternative_block_allowed(18, 1));
  CHECK(!none.is_alternative_block_allowed(5, 0));
  CHECK(none.is_alternative_block_allowed(1018, 1000));
  CHECK(!none.is_alternative_block_allowed(1019, 1000));
}

int main() {
  return check::run();
}
