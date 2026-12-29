// What the user types about other nodes: addresses, names and mistakes.
#include "check.h"

#include <initializer_list>
#include <string>
#include <vector>

#include "P2p/NetNodeConfig.h"

using namespace CryptoNote;

namespace {

bool read(NetNodeConfig& config, std::initializer_list<const char*> arguments) {
  namespace po = boost::program_options;
  std::vector<const char*> line{"sldd"};
  line.insert(line.end(), arguments);

  po::options_description options;
  NetNodeConfig::initOptions(options);
  po::variables_map vm;
  // The data folder belongs to the daemon, not to the network options.
  options.add_options()("data-dir", po::value<std::string>()->default_value("."));
  po::store(po::parse_command_line(static_cast<int>(line.size()), line.data(), options), vm);
  return config.init(vm);
}

}  // namespace

TEST("a node is given by address") {
  NetNodeConfig config;
  CHECK(read(config, {"--add-peer", "10.1.2.3:33711", "--add-exclusive-node", "10.1.2.4:1"}));
  CHECK(config.getPeers().size() == 1 && config.getPeers()[0].adr.port == 33711);
  CHECK(config.getExclusiveNodes().size() == 1 && config.getExclusiveNodes()[0].port == 1);
  CHECK(config.getPeerNames().empty() && config.getExclusiveNodeNames().empty());

  NetNodeConfig v6;
  CHECK(read(v6, {"--add-peer", "[2001:db8::1]:33711", "--p2p-bind-ip", "::1"}));
  CHECK(v6.getPeers().size() == 1 && v6.getPeers()[0].adr.ip == *System::IpAddress::parse("2001:db8::1"));
  CHECK(v6.getBindIp() == "::1");
  NetNodeConfig wrong;
  CHECK(!read(wrong, {"--p2p-bind-ip", "localhost"}));
}

TEST("a name does not swallow itself and the nodes after it") {
  NetNodeConfig config;
  CHECK(read(config, {"--add-exclusive-node", "s1_soldo:33711", "--add-exclusive-node", "10.1.2.4:33711",
    "--add-peer", "node.example:33710", "--add-peer", "10.1.2.5:33711", "--seed-node", "seed:1", "--add-priority-node", "friend:2"}));
  CHECK(config.getExclusiveNodeNames() == std::vector<std::string>{"s1_soldo:33711"});
  CHECK(config.getExclusiveNodes().size() == 1);
  CHECK(config.getPeerNames() == std::vector<std::string>{"node.example:33710"});
  CHECK(config.getPeers().size() == 1);
  CHECK(config.getSeedNodeNames() == std::vector<std::string>{"seed:1"});
  CHECK(config.getPriorityNodeNames() == std::vector<std::string>{"friend:2"});
}

TEST("several nodes may follow one option") {
  NetNodeConfig config;
  CHECK(read(config, {"--add-peer", "s1_soldo:33711", "friend:33711", "10.1.2.3:33711", "--add-peer", "one.more:1", "--hide-my-port"}));
  CHECK((config.getPeerNames() == std::vector<std::string>{"s1_soldo:33711", "friend:33711", "one.more:1"}));
  CHECK(config.getPeers().size() == 1);
  CHECK(config.getHideMyPort());
}

TEST("a mistake is reported, not ignored") {
  for (const char* text : {"10.1.2.3", "10.1.2.3:", "10.1.2.3:0", "10.1.2.3:70000", "10.1.2.3:33711x", "10.1.2.999:33711", "10.1.2:33711", ":33711", "seed", "seed:port", "2001:db8::1:33711"}) {
    NetNodeConfig config;
    CHECK(!read(config, {"--add-peer", text}));
    CHECK(config.getError().find(text) != std::string::npos);
    CHECK(config.getError().find("--add-peer") != std::string::npos);
  }
}

int main() { return check::run(); }
