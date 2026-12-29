// Rules of the coin that do not need a chain: deposits, reward, duplicate ring members, the reorganisation window.
#include "check.h"

#include <limits>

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
  boost::get<MultisignatureInput>(tx.inputs[0]).term = 0;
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
