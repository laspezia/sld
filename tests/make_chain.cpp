// make_chain <name> <blocks> <address> [<address> ...]: a test chain with money that can be spent already, for tools/wallet.ps1. The blocks go to the addresses
// in turn. Prints the height and the folder, it is in TEMP. A node started there mines on quickly: the last block is years old.
// With --prize at the end one more block goes to the first address, and it has won in the lottery.
#include "check_coins.h"

int main(int argc, char** argv) {
  using namespace check;
  if (argc < 4) {
    std::cout << "make_chain <name> <blocks> <address> [<address> ...] [--prize]\n";
    return 1;
  }
  const bool isPrizeAsked = std::string(argv[argc - 1]) == "--prize";
  if (isPrizeAsked) {
    --argc;
  }
  Node node(argv[1]);
  std::vector<AccountPublicAddress> to;
  for (int i = 3; i < argc; ++i) {
    AccountPublicAddress address;
    require(node.currency.parseAccountAddressString(argv[i], address), "the address is right");
    to.push_back(address);
  }
  for (int i = 0; i < std::atoi(argv[2]); ++i) {
    node.mine(to[i % to.size()]);
  }
  // The prize is in the hash of the block before. It is looked for among the blocks nobody has seen yet, about 140 of them
  for (uint64_t later = 0; isPrizeAsked; ++later) {
    difficulty_type difficulty = 0;
    Block fresh = node.next(to[0], difficulty);
    fresh.timestamp += later;
    require(prove(fresh, difficulty), "the proof of work is found");
    uint64_t reward = 0;
    int64_t emission = 0;
    require(node.currency.getBlockReward(0, 0, 0, 0, node.height() + 1, reward, emission, get_block_hash(fresh)), "there is a reward");
    if (node.currency.isPrize(node.height() + 1, reward)) {
      require(node.take(node.entry(fresh)).m_added_to_main_chain, "the lucky block is accepted");
      node.mine(to[0]);
      break;
    }
  }
  std::cout << node.height() << " " << node.folder.string() << "\n";
}
