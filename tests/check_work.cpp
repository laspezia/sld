// The proof of work changes at some height: the chain goes on, and nobody can use the old work after it or the new one before.
#include "check_coins.h"

#include <thread>

#include "Common/StringTools.h"

#if defined(_MSC_VER)
#define A2_VISCTL
#endif
#include <argon2.h>

using namespace CryptoNote;
using namespace check;

namespace {

constexpr uint32_t CHANGE = 8;

difficulty_type difficultyOf(Node& node, uint32_t height) {
  difficulty_type result = 0;
  require(node.node->getBlockDifficulty(height, result), "the block has a difficulty");
  return result;
}

}

TEST("Argon2 gives what its library gives, whatever the memory was used for before") {
  Crypto::cn_context context;
  std::string data(76, '\0');
  for (int round = 0; round < 20; ++round) {
    data[round] = static_cast<char>(round * 7 + 1);
    for (const uint32_t memory : {1024u, 256u, 8u, 512u}) {
      Crypto::Hash hash;
      Crypto::argon2d_slow_hash(context, data.data(), data.size(), memory, hash);
      Crypto::Hash expected;
      CHECK(argon2d_hash_raw(1, memory, 1, data.data(), data.size(), data.data(), 16, &expected, sizeof expected) == ARGON2_OK);
      CHECK(hash == expected);
    }
  }
  // For ever: the blocks made with it have to stay good
  Crypto::Hash hash;
  Crypto::argon2d_slow_hash(context, "The quick brown fox jumps over the lazy dog", 43, 256, hash);
  const std::string text = Common::podToHex(hash);
  CHECK(text == "905436900f98de7e5956ecb6825d2f3ae1ecd0e997a4e7159affb63884b846c2");
  if (text != "905436900f98de7e5956ecb6825d2f3ae1ecd0e997a4e7159affb63884b846c2") {
    std::cout << "    " << text << '\n';
  }
}

TEST("the blocks of the test of 2019 are good") {
  // Three chains with different sizes of memory were mined then by the same machines, two blocks of each
  const struct { uint32_t memory; difficulty_type difficulty; const char* blob; } BLOCKS[] = {
    {256, 137260, "0100e78bd7e60500000000000000000000000000000000000000000000000000000000000000008f26a31389aff1df5e81f2a7a06ffe092a3a75a9125723272f874dc375853133ce6752ee01"},
    {256, 363018, "0100b88cd7e60500000000000000000000000000000000000000000000000000000000000000005414b87362218082adc778f6fdb85eb14b18908d672b726435708b16f11d5250fb86d98201"},
    {512, 140088, "0100e3cedae605000000000000000000000000000000000000000000000000000000000000000080478a9955841cad3c72b29627dd26946d0d860a5fc7636bd43f65a965d20c5b7127c5c801"},
    {512, 129472, "0100f3d0dae6050000000000000000000000000000000000000000000000000000000000000000821b7e37b36ede0737724a3a97093a39e86871f13fde4ea5009f11859fdb5d2fd0b124ca01"},
    {1024, 66984, "0100e3cfdae6050000000000000000000000000000000000000000000000000000000000000000c260e035ed5e7b31fd6235385e5897f7ff70406085ba761df2d397e227f2f64e114f032201"},
    {1024, 61174, "010087d3dae6050000000000000000000000000000000000000000000000000000000000000000af56ca4eb3caed2c8f7afeb7972a4858dfb52d419fda35c39aba15a3efb1b7a2e846e56801"}};
  Crypto::cn_context context;
  for (const auto& block : BLOCKS) {
    const BinaryArray blob = Common::fromHex(std::string(block.blob));
    for (const uint32_t memory : {256u, 512u, 1024u}) {
      Crypto::Hash work;
      Crypto::argon2d_slow_hash(context, blob.data(), blob.size(), memory, work);
      CHECK(check_hash(work, block.difficulty) == (memory == block.memory));
    }
  }
}

TEST("several threads do not mix their memory up") {
  const std::string data(76, 'x');
  Crypto::cn_context context;
  Crypto::Hash expected;
  Crypto::argon2d_slow_hash(context, data.data(), data.size(), 256, expected);
  std::atomic<int> wrong = 0;
  std::vector<std::jthread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&, i] {
      Crypto::cn_context own;
      for (int round = 0; round < 50; ++round) {
        Crypto::Hash hash;
        Crypto::argon2d_slow_hash(own, data.data(), data.size(), 256 << (round + i) % 3, hash);
        Crypto::argon2d_slow_hash(own, data.data(), data.size(), 256, hash);
        wrong += hash == expected ? 0 : 1;
      }
    });
  }
  threads.clear();
  CHECK(wrong == 0);
}

TEST("the chain goes over to the new work and back again after a roll back") {
  Node node("work", true, CHANGE);
  const AccountPublicAddress miner = newAccount().address;
  node.mine(miner, CHANGE + 3);
  CHECK(node.height() == CHANGE + 4);
  for (uint32_t height = 5; height < node.height(); ++height) {
    CHECK(node.block(height).majorVersion == (height < CHANGE ? BLOCK_MAJOR_VERSION_4 : BLOCK_MAJOR_VERSION_5));
  }

  // The same blocks for a node that looks at them in several threads, and for one that has them from the disk
  Node other("work2", true, CHANGE);
  other.copy(node);
  CHECK(other.tail() == node.tail());
  const Crypto::Hash tail = node.tail();
  other.node->rollback(6);
  CHECK(other.height() == node.height() - 6);
  other.copy(node);
  CHECK(other.tail() == tail);

  // Who has not been told of the change stays behind
  Node old("work3", true, 1000);
  for (uint32_t height = 1; height < CHANGE; ++height) {
    CHECK(old.take(node.entry(height)).m_added_to_main_chain);
  }
  CHECK(isRefused(old.take(node.entry(CHANGE))) && old.height() == CHANGE);
  old.mine(miner);
  CHECK(isRefused(node.take(old.entry(CHANGE))) && node.tail() == tail);
}

TEST("the work of one kind is not enough for a block of the other") {
  Node node("work4", true, CHANGE);
  const AccountPublicAddress miner = newAccount().address;
  node.mine(miner, CHANGE - 2);
  constexpr difficulty_type HARD = 300;
  Crypto::cn_context context;
  for (const uint8_t version : {BLOCK_MAJOR_VERSION_4, BLOCK_MAJOR_VERSION_5}) {
    const uint8_t another = version == BLOCK_MAJOR_VERSION_4 ? BLOCK_MAJOR_VERSION_5 : BLOCK_MAJOR_VERSION_4;
    difficulty_type difficulty = 0;
    Block block = node.next(miner, difficulty);
    CHECK(block.majorVersion == version);
    CHECK(prove(block, HARD));
    Crypto::Hash work;
    CHECK(node.currency.checkProofOfWork(context, block, HARD, work));
    BinaryArray blob;
    Crypto::Hash anotherWork;
    require(getProofOfWorkBlob(block, blob), "there is what to hash");
    computeProofOfWork(context, another, blob, anotherWork);
    CHECK(work != anotherWork && !check_hash(anotherWork, HARD));
    // A nonce that is good only for the other work
    uint32_t nonce = 0;
    for (bool isFound = false; !isFound; ++nonce) {
      block.nonce = nonce;
      require(getProofOfWorkBlob(block, blob), "there is what to hash");
      computeProofOfWork(context, another, blob, anotherWork);
      isFound = check_hash(anotherWork, HARD);
    }
    CHECK(!node.currency.checkProofOfWork(context, block, HARD, work));
    node.mine(miner);
  }
}

TEST("the live net goes over at the height that has been named") {
  const Currency live = CurrencyBuilder(check::log()).currency();
  CHECK(!live.argon2At(parameters::ARGON2_HEIGHT - 1) && live.argon2At(parameters::ARGON2_HEIGHT));
  // All that is known to be good stays before it
  CHECK(parameters::ARGON2_HEIGHT > std::ranges::max(CHECKPOINTS, {}, &CheckpointData::height).height);
}

TEST("the difficulty goes on from its place in the new hashes") {
  const Currency before = CurrencyBuilder(check::log()).testnet(true).argon2Height(0xFFFFFFFF).currency();
  const auto converted = [](difficulty_type work) { return work * parameters::ARGON2_SPEEDUP_NUMERATOR / parameters::ARGON2_SPEEDUP_DENOMINATOR; };
  // High enough for the present way to count, an even chain
  const uint32_t change = 30000;
  const Currency after = CurrencyBuilder(check::log()).testnet(true).argon2Height(change).currency();
  const size_t window = before.difficultyBlocksCount();
  constexpr difficulty_type OLD = 100000;
  std::vector<uint64_t> times;
  std::vector<difficulty_type> work;
  for (uint32_t height = change - static_cast<uint32_t>(window); height < change; ++height) {
    times.push_back(1600000000 + uint64_t(height) * parameters::DIFFICULTY_TARGET);
    work.push_back(uint64_t(height) * OLD);
  }
  const difficulty_type usual = before.nextDifficulty(times, work, change);
  CHECK(after.nextDifficulty(times, work, change - 1) == before.nextDifficulty(times, work, change - 1));
  for (uint32_t height = change; height < change + 2 * parameters::DIFFICULTY_ZAWY_WINDOW; ++height) {
    const difficulty_type next = after.nextDifficulty(times, work, height);
    CHECK(next > converted(usual) * 98 / 100 && next < converted(usual) * 102 / 100);
    // It goes on evenly: as many times more hashes in the same time
    times.erase(times.begin());
    work.erase(work.begin());
    times.push_back(times.back() + parameters::DIFFICULTY_TARGET);
    work.push_back(work.back() + converted(OLD));
  }
}

int main() { return check::run(); }
