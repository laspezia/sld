// make_chain <name> <blocks> <address> [<address> ...]: a test chain with money that can be spent already, for tools/wallet.ps1. The blocks go to the addresses
// in turn. Prints the height and the folder, it is in TEMP. A node started there mines on quickly: the last block is years old.
#include "check_coins.h"

int main(int argc, char** argv) {
  using namespace check;
  if (argc < 4) {
    std::cout << "make_chain <name> <blocks> <address> [<address> ...]\n";
    return 1;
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
  std::cout << node.height() << " " << node.folder.string() << "\n";
}
