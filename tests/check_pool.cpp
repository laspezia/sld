// The transaction pool: limits of size, who is pushed out, what is refused at the door.
#include "check.h"

#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/Currency.h"
#include "CryptoNoteCore/ITimeProvider.h"
#include "CryptoNoteCore/ITransactionValidator.h"
#include "CryptoNoteCore/TransactionPool.h"
#include "CryptoNoteCore/VerificationContext.h"
#include "Logging/LoggerGroup.h"

using namespace CryptoNote;

namespace {

// The pool asks the chain about inputs; here every input is good, the limits are what is tested.
class AlwaysValid : public ITransactionValidator {
public:
  bool checkTransactionInputs(const Transaction&, BlockInfo&) override { return true; }
  bool checkTransactionInputs(const Transaction&, BlockInfo&, BlockInfo&) override { return true; }
  bool haveSpentKeyImages(const Transaction&) override { return false; }
  bool checkTransactionSize(size_t) override { return true; }
};

struct Pool {
  Logging::LoggerGroup log;
  Currency currency = CurrencyBuilder(log).currency();
  AlwaysValid validator;
  RealTimeProvider time;
  tx_memory_pool pool{currency, validator, time, log};
  uint32_t next = 0;

  Transaction make(uint64_t fee) {
    KeyInput input;
    input.amount = 1000000 + fee;
    input.outputIndexes = {++next};
    memset(&input.keyImage, 0, sizeof input.keyImage);
    memcpy(&input.keyImage, &next, sizeof next);
    TransactionOutput output;
    output.amount = 1000000;
    output.target = KeyOutput{};
    Transaction tx;
    tx.version = TRANSACTION_VERSION_1;
    tx.unlockTime = 0;
    tx.inputs.push_back(input);
    tx.outputs.push_back(output);
    tx.signatures.push_back(std::vector<Crypto::Signature>(1));
    return tx;
  }

  tx_verification_context add(const Transaction& tx, bool keptByBlock = false) {
    tx_verification_context context{};
    pool.add_tx(tx, context, keptByBlock);
    return context;
  }

  void fill(uint64_t fee) {
    while (pool.get_transactions_count() < parameters::MEMPOOL_TX_COUNT_LIMIT) {
      add(make(fee));
    }
  }
};

}  // namespace

TEST("an ordinary transaction gets in and out") {
  Pool p;
  const Transaction tx = p.make(10);
  const auto context = p.add(tx);
  CHECK(context.m_added_to_pool && context.m_should_be_relayed && !context.m_verification_failed);
  Transaction taken;
  size_t size = 0;
  uint64_t fee = 0;
  CHECK(p.pool.take_tx(getObjectHash(tx), taken, size, fee));
  CHECK(fee == 10 && size > 0 && p.pool.get_transactions_count() == 0);
}

TEST("a full pool refuses the cheap and lets the expensive push out the cheapest") {
  Pool p;
  p.fill(10);
  const size_t limit = parameters::MEMPOOL_TX_COUNT_LIMIT;
  CHECK(p.pool.get_transactions_count() == limit);

  const auto same = p.add(p.make(10));
  CHECK(!same.m_added_to_pool && !same.m_should_be_relayed && !same.m_verification_failed);
  const auto cheap = p.add(p.make(1));
  CHECK(!cheap.m_added_to_pool);
  CHECK(p.pool.get_transactions_count() == limit);

  const Transaction rich = p.make(1000);
  CHECK(p.add(rich).m_added_to_pool);
  CHECK(p.pool.have_tx(getObjectHash(rich)));
  CHECK(p.pool.get_transactions_count() == limit);
}

TEST("transactions of a block are taken even when the pool is full") {
  Pool p;
  p.fill(10);
  CHECK(p.add(p.make(1), true).m_added_to_pool);
  CHECK(p.pool.get_transactions_count() == parameters::MEMPOOL_TX_COUNT_LIMIT + 1);
}

TEST("oversized extra and repeated ring members are refused, but not inside a block") {
  Pool p;
  Transaction fat = p.make(10);
  fat.extra.assign(parameters::MEMPOOL_TX_EXTRA_LIMIT + 1, 0);
  CHECK(p.add(fat).m_verification_failed);
  CHECK(p.add(fat, true).m_added_to_pool);

  Transaction twice = p.make(10);
  boost::get<KeyInput>(twice.inputs[0]).outputIndexes = {5, 0};
  twice.signatures[0].resize(2);
  CHECK(p.add(twice).m_verification_failed);
  CHECK(p.pool.get_transactions_count() == 1);
}

int main() {
  return check::run();
}
