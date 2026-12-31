// Real nodes in one program: they find each other, exchange blocks, and stand strangers who do not play by the rules.
#include "check.h"
#include "check_log.h"
#include "check_node.h"
#include "check_root.h"

#include <filesystem>
#include <iostream>
#include <list>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include <System/Context.h>
#include <System/Dispatcher.h>
#include <System/InterruptedException.h>
#include <System/TcpConnection.h>
#include <System/TcpConnector.h>
#include <System/Timer.h>

#include "Common/MemoryInputStream.h"
#include "Common/VectorOutputStream.h"
#include "CryptoNoteCore/Core.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/MinerConfig.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolHandler.h"
#include "P2p/LevinProtocol.h"
#include "P2p/NetNode.h"
#include "Serialization/BinaryInputStreamSerializer.h"
#include "Serialization/BinaryOutputStreamSerializer.h"
#include "WindowsFirewall/WindowsFirewall.h"

using namespace CryptoNote;
using namespace std::chrono_literals;
using System::IpAddress;

namespace {

Logging::LoggerGroup& silent = check::log();
System::Dispatcher* dispatcher;

const IpAddress V4 = *IpAddress::parse("127.0.0.1");
const IpAddress V6 = *IpAddress::parse("::1");

void pause(std::chrono::milliseconds time) { System::Timer(*dispatcher).sleep(time); }

template <typename Condition>
bool soon(Condition condition, std::chrono::milliseconds limit = 10s) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (!condition()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    pause(20ms);
  }
  return true;
}

NodeServer::Limits quick() {
  NodeServer::Limits limits;
  limits.handshake = 700ms;
  limits.checkInterval = 100ms;
  return limits;
}

class Node {
public:
  Node(uint16_t port, const std::vector<NetworkAddress>& peers = {}, NodeServer::Limits limits = {}, const std::string& bindIp = "127.0.0.1",
    const std::string& miningAddress = "", uint32_t forkHeight = parameters::FORK_HEIGHT_TESTNET) :
    port(port),
    folder(std::filesystem::temp_directory_path() / ("soldo-check-peers-" + std::to_string(port))),
    currency(CurrencyBuilder(silent).testnet(true).forkHeight(forkHeight).currency()),
    core(currency, nullptr, silent),
    protocol(currency, *dispatcher, core, nullptr, silent),
    server(*dispatcher, protocol, silent) {
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    protocol.set_p2p_endpoint(&server);
    core.set_cryptonote_protocol(&protocol);

    NetNodeConfig config;
    config.setTestnet(true);
    config.setBindIp(bindIp);
    config.setBindPort(port);
    config.setConfigFolder(folder.string());
    config.setP2pStateFilename("p2p.data");
    std::vector<PeerlistEntry> entries;
    for (const auto& peer : peers) {
      entries.push_back({peer, 0, 0});
    }
    config.setPeers(entries);
    server.limits = limits;
    CoreConfig coreConfig;
    coreConfig.configFolder = folder.string();
    MinerConfig minerConfig;
    minerConfig.miningThreads = miningAddress.empty() ? 0 : 1;
    minerConfig.startMining = miningAddress;
    started = server.init(config) && core.init(coreConfig, minerConfig, true);
    running.emplace(*dispatcher, [this] { server.run(); });
  }

  ~Node() {
    server.sendStopSignal();
    running->get();
    core.deinit();
    core.set_cryptonote_protocol(nullptr);
    server.deinit();
    protocol.set_p2p_endpoint(nullptr);
  }

  uint32_t height() { return core.get_current_blockchain_height(); }
  size_t incoming() { return server.get_connections_count() - server.get_outgoing_connections_count(); }

  bool mine() { return check::mine(core); }

  uint16_t port;
  std::filesystem::path folder;
  Currency currency;
  CryptoNote::core core;
  CryptoNoteProtocolHandler protocol;
  NodeServer server;
  bool started = false;
  std::optional<System::Context<>> running;
};

// However slow the machine is, only a chain that does not grow at all is a failure
bool growsTo(Node& node, uint32_t height) {
  while (node.height() < height) {
    const uint32_t before = node.height();
    if (!soon([&] { return node.height() > before; }, 30s)) {
      return false;
    }
  }
  return node.height() == height;
}

// A stranger that says whatever it wants.
class Stranger {
public:
  explicit Stranger(const Node& node, const IpAddress& ip = V4) :
    connection(System::TcpConnector(*dispatcher).connect(ip, node.port)),
    protocol(connection, [](uint32_t) { return size_t(1) << 26; }) {
  }

  template <typename Response = COMMAND_HANDSHAKE::response>
  bool introduce(Response& response, PeerIdType id = 77, uint32_t myPort = 0) {
    COMMAND_HANDSHAKE::request request{};
    request.node_data.network_id = CRYPTONOTE_NETWORK;
    request.node_data.network_id.bytes[0] += 1;
    request.node_data.version = 1;
    request.node_data.peer_id = id;
    request.node_data.my_port = myPort;
    request.node_data.local_time = static_cast<uint64_t>(time(nullptr));
    request.payload_data = sync;
    return protocol.invoke(COMMAND_HANDSHAKE::ID, request, response);
  }

  bool introduceTo(const Node& node) {
    node.protocol.get_payload_sync_data(sync);
    COMMAND_HANDSHAKE::response response;
    return introduce(response);
  }

  void header(uint64_t signature, uint64_t size, uint32_t command) {
    BinaryArray bytes(33);
    memcpy(&bytes[0], &signature, 8);
    memcpy(&bytes[8], &size, 8);
    memcpy(&bytes[17], &command, 4);
    connection.write(bytes.data(), bytes.size());
  }

  template <typename Message>
  void notify(const typename Message::request& message) {
    protocol.sendMessage(Message::ID, LevinProtocol::encode(message), false);
  }

  // The other side has closed the connection within the time
  bool isClosed(std::chrono::milliseconds limit = 3s) {
    System::Context<bool> reading(*dispatcher, [this] {
      try {
        uint8_t buffer[4096];
        while (connection.read(buffer, sizeof buffer) != 0) {
        }
      } catch (const System::InterruptedException&) {
        return false;
      } catch (const std::exception&) {
      }
      return true;
    });
    System::Context<> timer(*dispatcher, [&] {
      pause(limit);
      reading.interrupt();
    });
    return reading.get();
  }

  System::TcpConnection connection;
  LevinProtocol protocol;
  mutable CORE_SYNC_DATA sync{1, {}};
};

// What a command shows on the screen, line by line
template <typename Command>
std::vector<std::string> shownBy(Command command) {
  std::ostringstream screen;
  std::streambuf* const usual = std::cout.rdbuf(screen.rdbuf());
  command();
  std::cout.rdbuf(usual);
  // On Linux the colours are in the text
  std::istringstream lines(std::regex_replace(screen.str(), std::regex("\x1b\\[[0-9;]*m"), ""));
  std::vector<std::string> rows;
  for (std::string row; std::getline(lines, row);) {
    rows.push_back(row);
  }
  return rows;
}

const std::vector<std::string> ADDRESSES{"1.2.3.4", "255.255.255.255", "fd00::1", "2001:db8:1234:5678:9abc:def0:1234:5678"};

const uint64_t SIGNATURE = 0x0101010101012101ull;

}  // namespace

TEST("nodes find each other by IPv4 and IPv6 and exchange blocks") {
  Node a(45711, {}, {}, "");  // all addresses of both families
  CHECK(a.started);
  CHECK(a.mine() && a.mine());
  CHECK(a.height() == 3);

  Node b(45712, {{V4, 45711}});
  Node c(45713, {{V6, 45711}});
  CHECK(soon([&] { return b.height() == 3 && c.height() == 3; }));
  CHECK(b.server.get_outgoing_connections_count() == 1 && c.server.get_outgoing_connections_count() == 1);
  CHECK(a.incoming() == 2);

  CHECK(a.mine());
  CHECK(soon([&] { return b.height() == 4 && c.height() == 4; }));
  CHECK(c.mine());
  CHECK(soon([&] { return a.height() == 5 && b.height() == 5; }));
}

TEST("a long chain comes in many portions, from two nodes at once") {
  constexpr uint32_t LENGTH = 1501;
  Node a(45711);
  while (a.height() < LENGTH && check::mineInThePast(a.core)) {
  }
  CHECK(a.height() == LENGTH);

  Node b(45712, {{V4, 45711}});
  CHECK(growsTo(b, LENGTH));

  Node c(45713, {{V4, 45711}, {V4, 45712}});
  CHECK(growsTo(c, LENGTH));
  CHECK(c.core.get_tail_id() == a.core.get_tail_id());
  CHECK(soon([&] { return c.server.get_outgoing_connections_count() == 2; }));
  CHECK(a.server.get_connections_count() == 2 && b.server.get_connections_count() == 2);

  // Everybody goes on listening
  CHECK(check::mineInThePast(b.core));
  CHECK(soon([&] { return a.height() == LENGTH + 1 && c.height() == LENGTH + 1; }));
}

TEST("a node connects again after the other one has been restarted") {
  Node b(45712, {{V4, 45711}});
  {
    Node a(45711);
    CHECK(soon([&] { return a.incoming() == 1; }));
  }
  CHECK(soon([&] { return b.server.get_connections_count() == 0; }));
  Node a(45711);
  CHECK(soon([&] { return a.incoming() == 1; }, 30s));
}

// What an old daemon reads from the answer.
struct OldPeer {
  uint32_t ip;
  uint32_t port;
  uint64_t id;
  uint64_t last_seen;
};

struct OldResponse {
  basic_node_data node_data;
  CORE_SYNC_DATA payload_data;
  std::list<OldPeer> local_peerlist;

  void serialize(ISerializer& s) {
    KV_MEMBER(node_data)
    KV_MEMBER(payload_data)
    serializeAsBinary(local_peerlist, "local_peerlist", s);
  }
};

TEST("an old node understands the answer and gets IPv4 nodes only") {
  Node node(45711);
  const uint64_t now = static_cast<uint64_t>(time(nullptr));
  node.server.getPeerlistManager().addWhite({{*IpAddress::parse("1.2.3.4"), 33711}, 5, now - 60});
  node.server.getPeerlistManager().addWhite({{*IpAddress::parse("2001:db8::7"), 33711}, 6, now - 30});

  Stranger old(node);
  OldResponse response{};
  CHECK(old.introduce(response));
  CHECK(response.payload_data.current_height == 1);
  CHECK(response.local_peerlist.size() == 1);
  CHECK(!response.local_peerlist.empty() && response.local_peerlist.front().ip == 0x04030201 && response.local_peerlist.front().port == 33711);

  Stranger young(node);
  COMMAND_HANDSHAKE::response full{};
  CHECK(young.introduce(full, 78));
  CHECK(full.peers.size() == 2);
}

// It would take half of the neighbours of the other one, and nobody would know why
TEST("two nodes do not share a port, the second one tells which setting to change") {
  {
    Node node(45711, {}, {}, "");
    CHECK(node.started);
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "soldo-check-peers-second";
    std::filesystem::create_directories(folder);
    for (const char* where : {"", "127.0.0.1"}) {
      NetNodeConfig config;
      config.setTestnet(true);
      config.setBindIp(where);
      config.setBindPort(node.port);
      config.setConfigFolder(folder.string());
      config.setP2pStateFilename("p2p.data");
      std::string said;
      try {
        NodeServer(*dispatcher, node.protocol, silent).init(config);
      } catch (const std::exception& e) {
        said = e.what();
      }
      CHECK(said.find("45711") != std::string::npos && said.find("p2p-bind-port") != std::string::npos);
    }
    std::filesystem::remove_all(folder);
  }
  // The port is free again at once
  Node node(45711, {}, {}, "");
  CHECK(node.started);
}

TEST("garbage closes the connection") {
  Node node(45711, {}, quick());
  Stranger garbage(node);
  garbage.header(0x1234, 10, 1001);
  CHECK(garbage.isClosed());

  Stranger huge(node);
  huge.header(SIGNATURE, 90 * 1000 * 1000, COMMAND_HANDSHAKE::ID);
  CHECK(huge.isClosed());

  Stranger unreadable(node);
  unreadable.protocol.sendMessage(COMMAND_HANDSHAKE::ID, BinaryArray(100, 0x55), true);
  CHECK(unreadable.isClosed());
}

TEST("nothing is answered before the handshake") {
  Node node(45711, {}, quick());
  NOTIFY_REQUEST_GET_OBJECTS::request blocks;
  blocks.blocks.push_back(node.currency.genesisBlockHash());
  Stranger impatient(node);
  impatient.notify<NOTIFY_REQUEST_GET_OBJECTS>(blocks);
  CHECK(impatient.isClosed());

  // The same question is fine after it.
  Stranger polite(node);
  CHECK(polite.introduceTo(node));
  polite.notify<NOTIFY_REQUEST_GET_OBJECTS>(blocks);
  LevinProtocol::Command answer;
  do {
    CHECK(polite.protocol.readCommand(answer));
  } while (answer.command == NOTIFY_REQUEST_TX_POOL::ID);
  NOTIFY_RESPONSE_GET_OBJECTS::request objects;
  CHECK(answer.command == NOTIFY_RESPONSE_GET_OBJECTS::ID && LevinProtocol::decode(answer.buf, objects) && objects.blocks.size() == 1);
}

TEST("a second handshake, too many blocks and an impossible height close the connection") {
  Node node(45711, {}, quick());
  Stranger twice(node);
  CHECK(twice.introduceTo(node));
  COMMAND_HANDSHAKE::response response;
  CHECK(!twice.introduce(response));
  CHECK(twice.isClosed());

  Stranger greedy(node);
  CHECK(greedy.introduceTo(node));
  NOTIFY_REQUEST_GET_OBJECTS::request blocks;
  blocks.blocks.assign(5000, node.currency.genesisBlockHash());
  greedy.notify<NOTIFY_REQUEST_GET_OBJECTS>(blocks);
  CHECK(greedy.isClosed());

  Stranger liar(node);
  liar.sync = {4000000000u, {}};
  COMMAND_HANDSHAKE::response ignored;
  liar.introduce(ignored);
  CHECK(liar.isClosed());

  // The same lie told later, with a new block
  Stranger patient(node, V4);
  CHECK(patient.introduceTo(node));
  NOTIFY_NEW_BLOCK::request news{};
  news.current_blockchain_height = 4000000000u;
  patient.notify<NOTIFY_NEW_BLOCK>(news);
  CHECK(patient.isClosed());
  CHECK(node.protocol.getObservedHeight() < 10);
  CHECK(soon([&] { return node.server.get_connections_count() == 0; }));
  CHECK(node.protocol.getPeerCount() == 0);
}

TEST("a block that used to bring the node down closes only its own connection") {
  Node node(45711, {}, quick());
  CHECK(node.mine());
  Block many{};
  CHECK(node.core.getBlockByHash(node.core.get_tail_id(), many));
  many.transactionHashes.assign(100000, node.currency.genesisBlockHash());
  many.previousBlockHash = node.core.get_tail_id();
  const std::vector<std::string> blocks{check::Root{check::Root::SIMPLE, 6, 1, 6}.block(), Common::asString(toBinaryArray(many))};
  for (const std::string& block : blocks) {
    Stranger stranger(node);
    CHECK(stranger.introduceTo(node));
    NOTIFY_NEW_BLOCK::request news{};
    news.b.block = block;
    news.current_blockchain_height = node.height() + 1;
    news.hop = 1;
    stranger.notify<NOTIFY_NEW_BLOCK>(news);
    CHECK(stranger.isClosed(10s));
  }
  CHECK(node.mine() && node.height() == 3);
}

TEST("who does not introduce itself is not kept, and nobody takes all the places") {
  Node node(45711, {}, quick());
  std::vector<std::unique_ptr<Stranger>> crowd;
  for (size_t i = 0; i < node.server.limits.incomingFromAddress; ++i) {
    crowd.push_back(std::make_unique<Stranger>(node));
  }
  CHECK(soon([&] { return node.server.get_connections_count() == crowd.size(); }));
  Stranger extra(node);
  CHECK(extra.isClosed(300ms));
  CHECK(node.server.get_connections_count() == crowd.size());

  CHECK(soon([&] { return node.server.get_connections_count() == 0; }, 3s));
  Stranger late(node);
  CHECK(late.introduceTo(node));
}

TEST("who breaks the rules is not talked to for a while") {
  NodeServer::Limits limits = quick();
  limits.banLoopback = true;
  limits.ban = 1500ms;
  Node node(45711, {}, limits);
  Stranger bad(node);
  bad.header(0x1234, 10, 1001);
  CHECK(bad.isClosed());

  Stranger again(node);
  CHECK(again.isClosed(500ms));
  pause(1600ms);
  Stranger forgiven(node);
  CHECK(forgiven.introduceTo(node));
}

TEST("an old program after the fork does no harm to a new one at the same address") {
  constexpr uint32_t FORK = 6;  // the fifth block is the first one of version 4
  NodeServer::Limits limits;
  limits.banLoopback = true;
  Node old(45711, {}, limits, "127.0.0.1", "", 1000);
  const auto mine = [](Node& node) { return check::mineInThePast(node.core); };
  while (old.height() < FORK) {
    CHECK(mine(old));
  }
  Node a(45712, {{V4, 45711}}, limits, "127.0.0.1", "", FORK);
  CHECK(soon([&] { return a.height() == FORK; }));
  // The first block of the fork, by both rules, while they are connected
  CHECK(a.server.get_connections_count() == 1);
  CHECK(mine(old) && mine(old) && mine(old));
  CHECK(soon([&] { return a.server.get_connections_count() == 0; }));
  CHECK(mine(a) && a.height() == FORK + 1 && old.height() == FORK + 3);

  // New nodes come from the same address
  Node b(45713, {{V4, 45712}}, limits, "127.0.0.1", "", FORK);
  CHECK(soon([&] { return b.height() == a.height(); }));
  // And an old one does, again and again, with blocks of its own
  Node visitor(45714, {{V4, 45713}}, {}, "127.0.0.1", "", 1000);
  CHECK(soon([&] { return visitor.height() == FORK; }));
  while (visitor.height() < FORK + 5) {
    CHECK(mine(visitor));
  }
  CHECK(soon([&] { return b.server.getOldProgramsCount() == 1; }));
  pause(3s);
  CHECK(visitor.height() == FORK + 5 && b.height() == FORK + 1);
  CHECK(mine(a));
  CHECK(soon([&] { return b.height() == a.height(); }));
  Node c(45715, {{V4, 45713}}, limits, "127.0.0.1", "", FORK);
  CHECK(soon([&] { return c.height() == a.height(); }));
}

TEST("a silent connection is closed") {
  NodeServer::Limits limits = quick();
  limits.silence = 500ms;
  Node node(45711, {}, limits);
  Stranger silentOne(node);
  CHECK(silentOne.introduceTo(node));
  CHECK(silentOne.isClosed());
}

TEST("home addresses are told and believed only at home") {
  const uint64_t now = 1000000;
  const auto peer = [&](const char* ip, uint64_t age = 10) { return PeerlistEntry{{*IpAddress::parse(ip), 33711}, 1, now - age}; };
  const IpAddress neighbour = *IpAddress::parse("192.168.1.2");
  const IpAddress faraway = *IpAddress::parse("8.8.8.8");

  PeerlistManager peers;
  peers.merge({peer("192.168.1.3"), peer("1.2.3.4"), peer("127.0.0.1"), peer("fd00::1"), peer("2001:db8::1")}, faraway);
  CHECK(peers.get_gray_peers_count() == 2);
  peers.merge({peer("192.168.1.3"), peer("fd00::1"), peer("::1")}, neighbour);
  CHECK(peers.get_gray_peers_count() == 4);

  peers.addWhite(peer("192.168.1.3"));
  peers.addWhite(peer("1.2.3.4", 5));
  peers.addManually({{*IpAddress::parse("5.6.7.8"), 1}, 1, 0});  // nobody has talked to it yet
  CHECK(peers.get_gray_peers_count() == 2 && peers.get_white_peers_count() == 3);
  CHECK(peers.tell(faraway, 250).size() == 1);
  CHECK(peers.tell(neighbour, 250).size() == 2);
  CHECK(peers.tell(neighbour, 1).size() == 1 && peers.tell(neighbour, 1)[0].adr.ip == *IpAddress::parse("1.2.3.4"));

  PeerlistManager trusting;
  trusting.setAllowPrivate(true);
  trusting.merge({peer("192.168.1.3")}, faraway);
  CHECK(trusting.get_gray_peers_count() == 1);

  for (uint32_t i = 0; i < 1000; ++i) {
    peers.merge({{{IpAddress::fromV4(0x08000000 + i), 1}, i, now - i}}, faraway);
  }
  CHECK(peers.get_gray_peers_count() == P2P_LOCAL_GRAY_PEERLIST_LIMIT);
  CHECK(peers.gray().front().last_seen == now);
}

TEST("a node mines only when there is somebody to show the blocks to") {
  const AccountPublicAddress miner{generateKeyPair().publicKey, generateKeyPair().publicKey};
  Node a(45711);
  uint32_t left = 0;
  a.protocol.watchLoneliness({a.folder, [] { return 0u; }, [&](uint32_t count) { left = count; }});
  CHECK(soon([&] { return a.protocol.isAlone(); }));
  System::Timer(*dispatcher).sleep(1500ms);
  CHECK(a.core.get_miner().start(miner, 1));
  System::Timer(*dispatcher).sleep(2s);
  CHECK(a.height() == 1);
  {
    Node b(45712, {{V4, 45711}});
    CHECK(soon([&] { return a.height() > 2 && b.height() > 1; }));
    CHECK(!a.protocol.isAlone());
  }
  // The neighbour has gone
  CHECK(soon([&] { return a.protocol.isAlone(); }));
  System::Timer(*dispatcher).sleep(1500ms);
  const uint32_t height = a.height();
  System::Timer(*dispatcher).sleep(2s);
  CHECK(a.height() == height && left == 0);
  a.core.get_miner().stop();
}

TEST("programs are answered without neighbours only if that is allowed") {
  Node a(45711);
  a.protocol.watchLoneliness({a.folder, [] { return 0u; }, [](uint32_t) {}});
  CHECK(!a.protocol.isReady());
  Node b(45712);
  b.protocol.allowAlone();
  CHECK(b.protocol.isReady());
  {
    // Until the chain of the neighbour is taken there is nothing to say
    Stranger stranger(b);
    stranger.sync.current_height = 5;
    stranger.sync.top_id.data[0] = 1;
    COMMAND_HANDSHAKE::response response;
    CHECK(stranger.introduce(response));
    CHECK(soon([&] { return b.protocol.getPeerCount() == 1; }));
    CHECK(!b.protocol.isReady());
  }
  CHECK(soon([&] { return b.protocol.getPeerCount() == 0; }));
  CHECK(b.protocol.isReady());
}

TEST("the mining from the settings begins without neighbours only if that is allowed") {
  const std::string address = CurrencyBuilder(silent).testnet(true).currency().accountAddressAsString({generateKeyPair().publicKey, generateKeyPair().publicKey});
  Node waiting(45711, {}, {}, "127.0.0.1", address);
  Node alone(45712, {}, {}, "127.0.0.1", address);
  alone.protocol.allowAlone(300ms);
  CHECK(waiting.started && alone.started);
  CHECK(soon([&] { return alone.height() > 2; }));
  CHECK(waiting.height() == 1 && !waiting.core.get_miner().is_mining());
  {
    // Whoever comes later gets the blocks, and the mining goes on
    Node c(45713, {{V4, 45712}});
    CHECK(soon([&] { return c.height() > 2; }));
    CHECK(alone.core.get_miner().is_mining());
  }
  alone.core.get_miner().stop();
}

TEST("a lonely node throws its branch away once and waits") {
  const std::filesystem::path folder = std::filesystem::temp_directory_path() / "soldo-check-alone";
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  uint32_t droppable = 5000;
  std::vector<uint32_t> left;
  const auto make = [&] { return LoneNode({folder, [&] { return droppable; }, [&](uint32_t count) { left.push_back(count); }, 300s}); };
  const LoneNode::Clock::time_point start{};
  {
    LoneNode node = make();
    node.look(0, 1000, 999, 1000, start);
    node.look(0, 1000, 999, 1000, start + 299s);
    CHECK(left.empty());
    // A neighbour comes for a moment: the time is counted anew
    node.look(1, 1000, 999, 1000, start + 299s);
    node.look(0, 1000, 999, 1000, start + 301s);
    node.look(0, 1000, 999, 1000, start + 600s);
    CHECK(left.empty());
    // Enough power behind the chain: it is not ours alone
    node.look(0, 1000, 1000, 1000, start + 5000s);
    CHECK(left.empty());
    node.look(0, 1000, 999, 1000, start + 5001s);
    node.look(0, 1000, 999, 1000, start + 5002s);
    CHECK(left == std::vector<uint32_t>{100});
  }
  // After the new start there are 900 blocks. Still alone: nothing more is thrown away
  {
    LoneNode node = make();
    node.look(0, 900, 10, 1000, start);
    node.look(0, 900, 10, 1000, start + 9000s);
    CHECK(left.size() == 1);
    // unless it has grown again
    node.look(0, 901, 10, 1000, start + 9001s);
    CHECK(left.size() == 2);
  }
  // There have been neighbours, so the next time counts from the beginning
  {
    LoneNode node = make();
    node.look(2, 700, 0, 1000, start);
    node.look(0, 700, 10, 1000, start + 1s);
    droppable = 30;
    node.look(0, 700, 10, 1000, start + 400s);
    CHECK(left.size() == 3 && left.back() == 30);
  }
  // What is under a checkpoint stays
  LoneNode node = make();
  droppable = 0;
  node.look(0, 5000, 10, 1000, start);
  node.look(0, 5000, 10, 1000, start + 400s);
  CHECK(left.size() == 3);
  std::filesystem::remove_all(folder);
}

TEST("the list of connections keeps its columns whatever the addresses are") {
  struct Neighbours : p2p_endpoint_stub {
    void for_each_connection(std::function<void(CryptoNoteConnectionContext&, PeerIdType)> f) override {
      for (auto& [context, id] : list) {
        f(context, id);
      }
    }
    std::vector<std::pair<CryptoNoteConnectionContext, PeerIdType>> list;
  };
  Neighbours neighbours;
  for (size_t i = 0; i < ADDRESSES.size(); ++i) {
    CryptoNoteConnectionContext context;
    context.m_remote = {*IpAddress::parse(ADDRESSES[i]), 65535};
    context.m_is_income = i % 2 == 0;
    context.m_started = time(nullptr) - (i == 0 ? 0 : 99999999);
    context.m_remote_blockchain_height = i == 0 ? 0 : 99999999;
    context.m_state = i == 0 ? CryptoNoteConnectionContext::state_idle : CryptoNoteConnectionContext::state_pool_sync_required;
    neighbours.list.emplace_back(context, i == 0 ? 0 : ~PeerIdType(0));
  }

  Node node(45711);
  node.protocol.set_p2p_endpoint(&neighbours);
  std::vector<std::string> rows = shownBy([&] { node.protocol.log_connections(); });
  node.protocol.set_p2p_endpoint(&node.server);
  std::erase_if(rows, [](const std::string& row) { return !row.starts_with("InOut") && !row.starts_with("["); });
  CHECK(rows.size() == ADDRESSES.size() + 1);
  const size_t place = rows.at(0).find("Remote Host");
  CHECK(place != std::string::npos && rows[0].ends_with("Remote Host"));
  for (size_t i = 0; i < ADDRESSES.size(); ++i) {
    const std::string& row = rows.at(i + 1);
    CHECK(row.substr(place) == System::endpointToString(*IpAddress::parse(ADDRESSES[i]), 65535));
    CHECK(row[place - 1] == ' ' && row.size() < 120);
    CHECK(row.find('\t') == std::string::npos);
    for (const char* name : {"Peer id", "Alive, s", "Height", "State"}) {
      const size_t column = rows[0].find(name);
      CHECK(row[column - 1] == ' ' && row[column] != ' ');
    }
  }
}

TEST("the list of known nodes keeps its columns whatever the addresses are") {
  Node node(45711);
  PeerlistManager& peers = node.server.getPeerlistManager();
  const uint64_t now = static_cast<uint64_t>(time(nullptr));
  const std::vector<PeerIdType> ids{0, 1, 0x123456789abcdef, ~PeerIdType(0)};
  const std::vector<uint64_t> seen{0, now, now - 99999999, 1};
  for (size_t i = 0; i < ADDRESSES.size(); ++i) {
    peers.addWhite({{*IpAddress::parse(ADDRESSES[i]), 65535}, ids[i], seen[i]});
  }
  std::vector<std::string> rows = shownBy([&] { node.server.log_peerlist(); });
  for (const std::string& address : ADDRESSES) {
    peers.remove({*IpAddress::parse(address), 65535});  // not to call them
  }
  std::erase_if(rows, [](const std::string& row) { return row.find("seen: ") == std::string::npos; });
  CHECK(rows.size() == ADDRESSES.size());
  std::vector<std::string> shown;
  for (const std::string& row : rows) {
    CHECK(row.find("seen: ") == 18 && row[17] == ' ' && row[43] == ' ' && row[44] != ' ' && row.size() < 100);
    shown.push_back(row.substr(44));
  }
  for (const std::string& address : ADDRESSES) {
    CHECK(std::count(shown.begin(), shown.end(), System::endpointToString(*IpAddress::parse(address), 65535)) == 1);
  }
}

TEST("the list of nodes is saved, and the old file is read") {
  PeerlistManager peers;
  peers.addWhite({{*IpAddress::parse("1.2.3.4"), 33711}, 5, 100});
  peers.addWhite({{*IpAddress::parse("2001:db8::7"), 33712}, 6, 200});
  BinaryArray file;
  Common::VectorOutputStream out(file);
  BinaryOutputStreamSerializer writer(out);
  peers.serialize(writer);

  PeerlistManager loaded;
  Common::MemoryInputStream in(file.data(), file.size());
  BinaryInputStreamSerializer reader(in);
  loaded.serialize(reader);
  CHECK(loaded.white().size() == 2 && loaded.white()[0].adr.ip == *IpAddress::parse("2001:db8::7") && loaded.white()[1].adr.port == 33711);

  BinaryArray old;
  Common::VectorOutputStream oldOut(old);
  BinaryOutputStreamSerializer s(oldOut);
  uint8_t version = 1;
  size_t white = 1, gray = 0;
  uint32_t ip = 0x04030201, port = 33711;
  uint64_t id = 9, seen = 300;
  s(version, "version");
  s.beginArray(white, "whitelist");
  s(ip, "ip"); s(port, "port"); s(id, "id"); s(seen, "last_seen");
  s.beginArray(gray, "graylist");
  Common::MemoryInputStream oldIn(old.data(), old.size());
  BinaryInputStreamSerializer oldReader(oldIn);
  loaded.serialize(oldReader);
  CHECK(loaded.white().size() == 1 && loaded.white()[0].adr.ip == *IpAddress::parse("1.2.3.4") && loaded.white()[0].last_seen == 300);
}

int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[]) {
#ifdef _WIN32
  // Some nodes here listen to everybody, and Windows would ask about it in every new build folder
  int exitCode = 0;
  if (WindowsFirewall::isHelper(argc, argv, exitCode)) {
    return exitCode;
  }
  WindowsFirewall::open({{45711}});
#endif
  System::Dispatcher d;
  dispatcher = &d;
  return check::run();
}
