#include "NetNode.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>

#include <miniupnpc/miniupnpc.h>
#include <miniupnpc/upnpcommands.h>

#include <System/Event.h>
#include <System/InterruptedException.h>
#include <System/Resolver.h>
#include <System/TcpConnector.h>

#include "Common/ConsoleTools.h"
#include "Common/StdInputStream.h"
#include "Common/StdOutputStream.h"
#include "Common/StringTools.h"
#include "Common/Util.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"
#include "Serialization/BinaryInputStreamSerializer.h"
#include "Serialization/BinaryOutputStreamSerializer.h"
#include "crypto/crypto.h"
#include "zrainbow.h"

using namespace Common;
using namespace Logging;
using namespace std::chrono_literals;

namespace CryptoNote {

namespace {

constexpr size_t PEERS_TO_TELL = 250;
constexpr size_t MAX_PINGS_BACK = 32;

size_t messageLimit(uint32_t command, bool introduced) {
  if (!introduced) {
    return 256 * 1024;
  }
  switch (command) {
  case NOTIFY_RESPONSE_GET_OBJECTS::ID:  // up to BLOCKS_SYNCHRONIZING_DEFAULT_COUNT whole blocks
  case NOTIFY_NEW_BLOCK::ID:
  case NOTIFY_NEW_TRANSACTIONS::ID:      // old nodes send their whole pool at once
    return 100 * 1000 * 1000;
  default:
    return 4 * 1024 * 1024;
  }
}

// Closer to the beginning more often: the freshest nodes are there.
size_t random_index(size_t max_index) {
  if (max_index == 0) {
    return 0;
  }
  const size_t x = Crypto::rand<size_t>() % (max_index + 1);
  return x * x * x / (max_index * max_index);
}

// The address goes last: its length is anything, and nothing after it has to be aligned
std::string print_peerlist_to_string(const std::vector<PeerlistEntry>& peers) {
  const uint64_t now = static_cast<uint64_t>(time(nullptr));
  std::ostringstream ss;
  ss << std::left;
  for (const PeerlistEntry& peer : peers) {
    const std::string seen = peer.last_seen == 0 ? "never" : Common::timeIntervalToString(now - std::min(now, peer.last_seen));
    ss << std::setw(18) << std::hex << peer.id << std::dec << std::setw(26) << "seen: " + seen << peer.adr << std::endl;
  }
  return ss.str();
}

template <typename Command, typename Handler>
int invokeAdaptor(const BinaryArray& in, BinaryArray& out, Handler handler) {
  typename Command::request request{};
  if (!LevinProtocol::decode(in, request)) {
    throw ProtocolViolation("message " + std::to_string(static_cast<int>(Command::ID)) + " cannot be read");
  }
  typename Command::response response{};
  const int result = handler(request, response);
  out = LevinProtocol::encode(response);
  return result;
}

void addPortMapping(Logging::LoggerRef& logger, uint32_t port) {
	// Add UPnP port mapping
	logger(INFO) 
		<< "Attempting to add IGD port mapping via UPnP.";

	int result;
//zz
	//UPNPDev* deviceList = upnpDiscover(1000, NULL, NULL, 0, 0, &result);
	UPNPDev* deviceList = upnpDiscover(1000, NULL, NULL, 0, 0, 2, &result);
//zz
	UPNPUrls urls;
	IGDdatas igdData;

	char lanAddress[64];

	result = UPNP_GetValidIGD(deviceList, &urls, &igdData, lanAddress, sizeof lanAddress);
	freeUPNPDevlist(deviceList);
  
	if (result != 0) {
		if (result == 1) {
			std::ostringstream portString;
			portString << port;
			
			if (UPNP_AddPortMapping(urls.controlURL, igdData.first.servicetype, portString.str().c_str(), portString.str().c_str(), lanAddress, CryptoNote::CRYPTONOTE_TICKER, "TCP", 0, "0") != 0) {
				logger(ERROR) 
					<< "UPNP_AddPortMapping failed.";
			} else {
				logger(INFO, BRIGHT_GREEN) << "Added IGD port mapping.";
			}
		} else if (result == 2) {
			logger(INFO) 
				<< "IGD was found but reported as not connected.";
		} else if (result == 3) {
			logger(INFO) 
				<< "UPnP device was found but not recoginzed as IGD.";
		} else {
			logger(ERROR) 
				<< "UPNP_GetValidIGD returned an unknown result code.";
		}

		FreeUPNPUrls(&urls);
	} else {
		logger(INFO) 
			<< "No IGD was found.";
	}
}
}  // namespace

// --------------------------------
// P2pConnectionContext
// --------------------------------
P2pConnectionContext::P2pConnectionContext(System::Dispatcher& dispatcher, Logging::ILogger& log, System::TcpConnection&& conn) :
  connection(std::move(conn)),
  logger(log, "node_server"),
  queueEvent(dispatcher) {
}

bool P2pConnectionContext::pushMessage(P2pMessage&& msg) {
  writeQueueSize += msg.buffer.size();
  if (writeQueueSize > P2P_CONNECTION_MAX_WRITE_BUFFER_SIZE) {
    logger(DEBUGGING) << *this << "Write queue overflows. Interrupt connection";
    interrupt();
    return false;
  }

  writeQueue.push_back(std::move(msg));
  queueEvent.set();
  return true;
}

std::vector<P2pMessage> P2pConnectionContext::popBuffer() {
  writeOperationStartTime = TimePoint();
  while (writeQueue.empty() && !stopped) {
    queueEvent.wait();
  }

  std::vector<P2pMessage> messages(std::move(writeQueue));
  writeQueue.clear();
  writeQueueSize = 0;
  writeOperationStartTime = Clock::now();
  queueEvent.clear();
  return messages;
}

P2pConnectionContext::Clock::duration P2pConnectionContext::writeDuration(TimePoint now) const {
  return writeOperationStartTime == TimePoint() ? Clock::duration::zero() : now - writeOperationStartTime;
}

void P2pConnectionContext::interrupt() {
  logger(DEBUGGING) << *this << "Interrupt connection";
  stopped = true;
  queueEvent.set();
  if (context != nullptr) {
    context->interrupt();
  }
}

// --------------------------------
// NodeServer: start and stop
// --------------------------------
NodeServer::NodeServer(System::Dispatcher& dispatcher, CryptoNoteProtocolHandler& payload_handler, Logging::ILogger& log) :
  m_dispatcher(dispatcher),
  m_payload_handler(payload_handler),
  logger(log, "node_server"),
  m_workingContextGroup(dispatcher),
  m_stopEvent(dispatcher),
  m_idleTimer(dispatcher),
  m_timeoutTimer(dispatcher),
  m_timedSyncTimer(dispatcher),
  m_connections_maker_interval(1),
  m_peerlist_store_interval(60 * 30, false) {
}

bool NodeServer::init(const NetNodeConfig& config) {
  if (!config.getTestnet()) {
    for (const char* seed : SEED_NODES) {
      append_net_address(m_seed_nodes, seed);
    }
  } else {
    m_network_id.bytes[0] += 1;
  }

  m_config_folder = config.getConfigFolder();
  m_p2p_state_filename = config.getP2pStateFilename();
  init_config();
  if (!handleConfig(config)) {
    logger(ERROR, BRIGHT_RED) << "Failed to handle command line";
    return false;
  }

  listen(config.getBindIp(), config.getBindPort());
  if (m_external_port != 0) {
    logger(INFO) << "External port defined as " << m_external_port;
  }

  // A node on 127.0.0.1 is not reachable from outside, so there is nothing to ask the router for.
  const auto bindIp = System::IpAddress::parse(config.getBindIp());
  if (!config.getUpnp() || (bindIp && bindIp->isLoopback())) {
    logger(INFO) << "UPnP port mapping skipped";
  } else {
    addPortMapping(logger, m_listeningPort);
  }

  return true;
}

void NodeServer::listen(const std::string& bindIp, uint16_t port) {
  m_listeningPort = port;
  try {
    if (const auto address = System::IpAddress::parse(bindIp)) {
      m_listener = System::TcpListener(m_dispatcher, *address, port);
      logger(INFO, BRIGHT_GREEN) << "Net service bound on " << System::endpointToString(*address, port);
      return;
    }
    try {
      m_listener = System::TcpListener(m_dispatcher, System::IpAddress(), port);
      logger(INFO, BRIGHT_GREEN) << "Net service bound on port " << port << ", IPv6 and IPv4";
    } catch (const std::exception& e) {
      logger(DEBUGGING) << "No IPv6 here: " << e.what();
      m_listener = System::TcpListener(m_dispatcher, System::IpAddress::fromV4(0), port);
      logger(INFO, BRIGHT_GREEN) << "Net service bound on port " << port << ", IPv4";
    }
  } catch (const std::exception& e) {
    throw std::runtime_error("Cannot listen to other nodes at port " + std::to_string(port) + ". Most often another node has it already, then give this one "
      "a port of its own: p2p-bind-port. (" + e.what() + ")");
  }
}

bool NodeServer::handleConfig(const NetNodeConfig& config) {
  m_external_port = config.getExternalPort();
  m_hide_my_port = config.getHideMyPort();
  m_peerlist.setAllowPrivate(config.getAllowLocalIp());

  std::vector<NetworkAddress> manual;
  for (const PeerlistEntry& peer : config.getPeers()) {
    manual.push_back(peer.adr);
  }
  for (const std::string& name : config.getPeerNames()) {
    append_net_address(manual, name);
  }
  // The nodes named by the user are both in the list and the first ones to connect to.
  m_priority_peers = manual;
  for (const NetworkAddress& address : manual) {
    m_peerlist.addManually({address, Crypto::rand<PeerIdType>(), 0});
  }

  const auto add = [this](std::vector<NetworkAddress>& nodes, const std::vector<NetworkAddress>& addresses, const std::vector<std::string>& names) {
    nodes.insert(nodes.end(), addresses.begin(), addresses.end());
    for (const std::string& name : names) {
      append_net_address(nodes, name);
    }
  };
  add(m_priority_peers, config.getPriorityNodes(), config.getPriorityNodeNames());
  add(m_seed_nodes, config.getSeedNodes(), config.getSeedNodeNames());
  add(m_exclusive_peers, config.getExclusiveNodes(), config.getExclusiveNodeNames());

  // An empty list means "connect to anybody", the opposite of what was asked.
  if (!config.getExclusiveNodeNames().empty() && m_exclusive_peers.empty()) {
    logger(ERROR, BRIGHT_RED) << "None of the exclusive nodes has been found";
    return false;
  }
  return true;
}

bool NodeServer::append_net_address(std::vector<NetworkAddress>& nodes, const std::string& hostAndPort) {
  const auto node = System::parseHostAndPort(hostAndPort);
  if (!node) {
    logger(ERROR, BRIGHT_RED) << "Failed to parse the address of a node: '" << hostAndPort << '\'';
    return false;
  }

  try {
    for (const System::IpAddress& ip : System::resolve(node->host)) {
      nodes.push_back({ip, node->port});
      logger(DEBUGGING) << node->host << " is " << nodes.back();
    }
  } catch (const std::exception& e) {
    logger(WARNING, BRIGHT_YELLOW) << "Node " << hostAndPort << ": " << e.what();
    return false;
  }
  return true;
}

void NodeServer::init_config() {
  m_peerId = Crypto::rand<PeerIdType>();
  try {
    std::ifstream file(m_config_folder + "/" + m_p2p_state_filename, std::ios::binary);
    if (file) {
      StdInputStream stream(file);
      BinaryInputStreamSerializer serializer(stream);
      serialize(serializer);
    }
  } catch (const std::exception& e) {
    logger(WARNING) << "The saved list of nodes cannot be read, starting with an empty one: " << e.what();
    m_peerlist = PeerlistManager();
  }
}

void NodeServer::serialize(ISerializer& s) {
  uint8_t version = 1;
  s(version, "version");
  if (version != 1) {
    throw std::runtime_error("unknown version");
  }
  m_peerlist.serialize(s);
  // It used to be kept. A node whose folder had been copied from another one took that other one for itself.
  PeerIdType former = m_peerId;
  s(former, "peer_id");
}

bool NodeServer::store_config() {
  try {
    if (!Tools::create_directories_if_necessary(m_config_folder)) {
      logger(WARNING) << "Failed to create data directory: " << m_config_folder;
      return false;
    }

    const std::string path = m_config_folder + "/" + m_p2p_state_filename;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
      logger(WARNING) << "Failed to save the list of nodes to " << path;
      return false;
    }

    StdOutputStream stream(file);
    BinaryOutputStreamSerializer serializer(stream);
    serialize(serializer);
    return true;
  } catch (const std::exception& e) {
    logger(WARNING) << "Failed to save the list of nodes: " << e.what();
  }
  return false;
}

bool NodeServer::run() {
  logger(INFO) << "Starting node_server";

  m_workingContextGroup.spawn([this] { acceptLoop(); });
  m_workingContextGroup.spawn([this] { onIdle(); });
  m_workingContextGroup.spawn([this] { timedSyncLoop(); });
  m_workingContextGroup.spawn([this] { timeoutLoop(); });

  m_stopEvent.wait();

  logger(INFO) << "Stopping node_server and its " << m_connections.size() << " connections...";
  interrupt_object(m_workingContextGroup);
  m_workingContextGroup.wait();

  logger(INFO) << "node_server loop stopped";
  return true;
}

bool NodeServer::sendStopSignal() {
  m_stop = true;
  m_dispatcher.remoteSpawn([this] {
    m_stopEvent.set();
    m_payload_handler.stop();
  });
  logger(INFO, BRIGHT_YELLOW) << "Stop signal sent";
  return true;
}

bool NodeServer::deinit() {
  return store_config();
}

// --------------------------------
// Messages
// --------------------------------
int NodeServer::handleCommand(const LevinProtocol::Command& cmd, BinaryArray& out, P2pConnectionContext& ctx, bool& handled) {
  handled = true;
  const bool introduced = ctx.m_state != CryptoNoteConnectionContext::state_befor_handshake;

  if (cmd.command == COMMAND_PING::ID) {
    return invokeAdaptor<COMMAND_PING>(cmd.buf, out, [&](auto& arg, auto& rsp) { return handle_ping(arg, rsp, ctx); });
  }
  if (cmd.command == COMMAND_HANDSHAKE::ID && !cmd.isResponse) {
    return invokeAdaptor<COMMAND_HANDSHAKE>(cmd.buf, out, [&](auto& arg, auto& rsp) { return handle_handshake(arg, rsp, ctx); });
  }
  if (!introduced) {
    throw ProtocolViolation("message " + std::to_string(cmd.command) + " before the handshake");
  }
  if (cmd.command == COMMAND_TIMED_SYNC::ID) {
    if (cmd.isResponse) {
      if (!handleTimedSyncResponse(cmd.buf, ctx)) {
        ctx.misbehaved();
      }
      return 0;
    }
    return invokeAdaptor<COMMAND_TIMED_SYNC>(cmd.buf, out, [&](auto& arg, auto& rsp) { return handle_timed_sync(arg, rsp, ctx); });
  }

  handled = false;
  return m_payload_handler.handleCommand(cmd.isNotify, cmd.command, cmd.buf, out, ctx, handled);
}

basic_node_data NodeServer::get_local_node_data() const {
  basic_node_data data;
  data.network_id = m_network_id;
  data.version = P2PProtocolVersion::CURRENT;
  data.local_time = static_cast<uint64_t>(time(nullptr));
  data.my_port = m_hide_my_port ? 0 : m_external_port != 0 ? m_external_port : m_listeningPort;
  data.peer_id = m_peerId;
  return data;
}

int NodeServer::handle_handshake(COMMAND_HANDSHAKE::request& arg, COMMAND_HANDSHAKE::response& rsp, P2pConnectionContext& context) {
  if (!context.m_is_income || context.m_state != CryptoNoteConnectionContext::state_befor_handshake) {
    throw ProtocolViolation("second or unexpected handshake");
  }
  if (arg.node_data.network_id != m_network_id) {
    logger(DEBUGGING) << context << "node of another network: " << arg.node_data.network_id;
    context.shutdown();
    return 1;
  }

  context.version = arg.node_data.version;
  // It comes again and again, and each time we would ask for its blocks only to refuse them
  if (const auto old = m_oldPrograms.find(arg.node_data.peer_id); old != m_oldPrograms.end() && old->second > Clock::now()) {
    logger(DEBUGGING) << context << "is an old program, we have already seen its blocks";
    context.shutdown();
    return 1;
  }
  if (!m_payload_handler.process_payload_sync_data(arg.payload_data, context, true)) {
    context.misbehaved();
    return 1;
  }
  context.peerId = arg.node_data.peer_id;

  pingBack(arg.node_data, context.m_remote.ip);

  rsp.peers = m_peerlist.tell(context.m_remote.ip, PEERS_TO_TELL);
  rsp.node_data = get_local_node_data();
  m_payload_handler.get_payload_sync_data(rsp.payload_data);
  logger(DEBUGGING, BRIGHT_GREEN) << context << "COMMAND_HANDSHAKE";
  return 1;
}

int NodeServer::handle_timed_sync(COMMAND_TIMED_SYNC::request& arg, COMMAND_TIMED_SYNC::response& rsp, P2pConnectionContext& context) {
  if (!m_payload_handler.process_payload_sync_data(arg.payload_data, context, false)) {
    context.misbehaved();
    return 1;
  }

  rsp.local_time = static_cast<uint64_t>(time(nullptr));
  rsp.peers = m_peerlist.tell(context.m_remote.ip, PEERS_TO_TELL);
  m_payload_handler.get_payload_sync_data(rsp.payload_data);
  logger(TRACE) << context << "COMMAND_TIMED_SYNC";
  return 1;
}

int NodeServer::handle_ping(COMMAND_PING::request&, COMMAND_PING::response& rsp, P2pConnectionContext& context) {
  logger(TRACE) << context << "COMMAND_PING";
  rsp.status = COMMAND_PING::STATUS_OK;
  rsp.peer_id = m_peerId;
  return 1;
}

bool NodeServer::handleTimedSyncResponse(const BinaryArray& in, P2pConnectionContext& context) {
  COMMAND_TIMED_SYNC::response rsp{};
  if (!LevinProtocol::decode(in, rsp)) {
    return false;
  }

  rememberPeers(std::move(rsp.peers), rsp.local_time, context);
  if (!context.m_is_income) {
    m_peerlist.addWhite({context.m_remote, context.peerId, static_cast<uint64_t>(time(nullptr))});
  }
  return m_payload_handler.process_payload_sync_data(rsp.payload_data, context, false);
}

// Only an address that has answered may be told to others. Meanwhile the guest gets its answer: a node behind a router cannot be
// reached, and it used to wait ten seconds for us to find that out.
void NodeServer::pingBack(const basic_node_data& node, const System::IpAddress& ip) {
  if (node.peer_id == m_peerId || node.my_port == 0 || node.my_port > UINT16_MAX || m_pingsBack >= MAX_PINGS_BACK) {
    return;
  }
  ++m_pingsBack;
  m_workingContextGroup.spawn([this, node, address = NetworkAddress{ip, static_cast<uint16_t>(node.my_port)}] {
    if (try_ping(node, address)) {
      m_peerlist.addWhite({address, node.peer_id, static_cast<uint64_t>(time(nullptr))});
      logger(TRACE) << "BACK PING SUCCESS, " << address << " added to whitelist";
    }
    --m_pingsBack;
  });
}

bool NodeServer::try_ping(const basic_node_data& node, const NetworkAddress& address) {
  try {
    COMMAND_PING::request req;
    COMMAND_PING::response rsp;
    bool answered = false;
    System::Context<> pingContext(m_dispatcher, [&] {
      auto connection = System::TcpConnector(m_dispatcher).connect(address.ip, address.port);
      answered = LevinProtocol(connection, [](uint32_t) { return messageLimit(COMMAND_PING::ID, false); }).invoke(COMMAND_PING::ID, req, rsp);
    });
    System::Context<> timeoutContext(m_dispatcher, [&] {
      System::Timer(m_dispatcher).sleep(std::chrono::milliseconds(P2P_DEFAULT_CONNECTION_TIMEOUT * 2));
      logger(DEBUGGING) << "Back ping timed out " << address;
      interrupt_object(pingContext);
    });

    pingContext.get();
    if (!answered || rsp.status != COMMAND_PING::STATUS_OK || rsp.peer_id != node.peer_id) {
      logger(DEBUGGING) << "Back ping of " << address << ": wrong answer";
      return false;
    }
  } catch (const std::exception& e) {
    logger(DEBUGGING) << "Back ping of " << address << " failed: " << e.what();
    return false;
  }
  return true;
}

void NodeServer::rememberPeers(std::vector<PeerlistEntry> peers, uint64_t remoteTime, const CryptoNoteConnectionContext& context) {
  // The clock of the other side may be wrong, only the age of the entries matters. An entry "from the future" used to
  // break the connection, though a second of rounding is enough for it.
  const uint64_t now = static_cast<uint64_t>(time(nullptr));
  for (PeerlistEntry& peer : peers) {
    const uint64_t age = remoteTime - std::min(remoteTime, peer.last_seen);
    peer.last_seen = peer.last_seen == 0 ? 0 : now - std::min(now, age);
  }
  logger(TRACE) << context << "REMOTE PEERLIST: \n" << print_peerlist_to_string(peers);
  m_peerlist.merge(peers, context.m_remote.ip);
}

// --------------------------------
// Sending
// --------------------------------
void NodeServer::forEachConnection(const std::function<void(P2pConnectionContext&)>& action) {
  // A copy of the numbers: the list may change during the action
  std::vector<net_connection_id> ids;
  ids.reserve(m_connections.size());
  for (const auto& [id, connection] : m_connections) {
    ids.push_back(id);
  }
  for (const net_connection_id id : ids) {
    const auto it = m_connections.find(id);
    if (it != m_connections.end()) {
      action(it->second);
    }
  }
}

void NodeServer::for_each_connection(std::function<void(CryptoNoteConnectionContext&, PeerIdType)> f) {
  for (auto& [id, connection] : m_connections) {
    f(connection, connection.peerId);
  }
}

void NodeServer::relay_notify_to_all(int command, const BinaryArray& data_buff, const net_connection_id* excludeConnection) {
  forEachConnection([&](P2pConnectionContext& conn) {
    if ((excludeConnection == nullptr || conn.m_connection_id != *excludeConnection) &&
        (conn.m_state == CryptoNoteConnectionContext::state_normal || conn.m_state == CryptoNoteConnectionContext::state_synchronizing)) {
      conn.pushMessage({P2pMessage::NOTIFY, static_cast<uint32_t>(command), data_buff});
    }
  });
}

void NodeServer::externalRelayNotifyToAll(int command, const BinaryArray& data_buff) {
  m_dispatcher.remoteSpawn([this, command, data_buff] { relay_notify_to_all(command, data_buff, nullptr); });
}

bool NodeServer::invoke_notify_to_peer(int command, const BinaryArray& buffer, const CryptoNoteConnectionContext& context) {
  const auto it = m_connections.find(context.m_connection_id);
  return it != m_connections.end() && it->second.pushMessage({P2pMessage::NOTIFY, static_cast<uint32_t>(command), buffer});
}

void NodeServer::timedSync() {
  COMMAND_TIMED_SYNC::request arg{};
  m_payload_handler.get_payload_sync_data(arg.payload_data);
  const BinaryArray message = LevinProtocol::encode(arg);
  forEachConnection([&](P2pConnectionContext& conn) {
    if (conn.m_state == CryptoNoteConnectionContext::state_normal || conn.m_state == CryptoNoteConnectionContext::state_idle) {
      conn.pushMessage({P2pMessage::COMMAND, COMMAND_TIMED_SYNC::ID, message});
    }
  });
}

// --------------------------------
// Outgoing connections
// --------------------------------
bool NodeServer::handshake(LevinProtocol& proto, P2pConnectionContext& context, bool just_take_peerlist) {
  COMMAND_HANDSHAKE::request arg{};
  COMMAND_HANDSHAKE::response rsp{};
  arg.node_data = get_local_node_data();
  m_payload_handler.get_payload_sync_data(arg.payload_data);

  if (!proto.invoke(COMMAND_HANDSHAKE::ID, arg, rsp)) {
    logger(DEBUGGING) << context << "no answer to the handshake";
    return false;
  }
  if (rsp.node_data.network_id != m_network_id) {
    logger(DEBUGGING) << context << "node of another network: " << rsp.node_data.network_id;
    return false;
  }
  if (rsp.node_data.peer_id == m_peerId) {
    logger(DEBUGGING) << context << "this is our own address";
    m_peerlist.remove(context.m_remote);
    return false;
  }

  context.version = rsp.node_data.version;
  rememberPeers(std::move(rsp.peers), rsp.node_data.local_time, context);
  if (just_take_peerlist) {
    return true;
  }

  if (!m_payload_handler.process_payload_sync_data(rsp.payload_data, context, true)) {
    logger(DEBUGGING) << context << "wrong height in the handshake";
    return false;
  }
  context.peerId = rsp.node_data.peer_id;
  logger(DEBUGGING) << context << "COMMAND_HANDSHAKE INVOKED OK";
  return true;
}

bool NodeServer::try_to_connect_and_handshake_with_new_peer(const NetworkAddress& address, bool just_take_peerlist) {
  if (isBanned(address.ip)) {
    return false;
  }

  Failures& failures = m_failures[address];
  failures.lastTry = Clock::now();
  if (connectAndHandshake(address, just_take_peerlist)) {
    m_failures.erase(address);
    return true;
  }

  Failures& again = m_failures[address];  // the list may have changed while we were connecting
  ++again.count;
  again.lastTry = Clock::now();
  if (m_failures.size() > 1000) {
    std::erase_if(m_failures, [this](const auto& item) { return !isWaiting(item.first); });
  }
  return false;
}

// Dead addresses take five seconds each. The longer an address is silent, the rarer it is asked, but a node left
// without any connection asks everybody again soon: most likely it was its own network that had failed.
bool NodeServer::isWaiting(const NetworkAddress& address) const {
  const auto it = m_failures.find(address);
  if (it == m_failures.end() || it->second.count == 0) {
    return false;
  }
  const auto limit = get_outgoing_connections_count() == 0 ? 20s : 600s;
  const auto pause = std::min<std::chrono::seconds>(5s * (1 << std::min(it->second.count, 8u)), limit);
  return Clock::now() < it->second.lastTry + pause;
}

bool NodeServer::connectAndHandshake(const NetworkAddress& address, bool just_take_peerlist) {
  logger(DEBUGGING) << "Connecting to " << address << "...";
  try {
    System::TcpConnection connection;
    try {
      System::Context<System::TcpConnection> connectionContext(m_dispatcher, [&] {
        return System::TcpConnector(m_dispatcher).connect(address.ip, address.port);
      });
      System::Context<> timeoutContext(m_dispatcher, [&] {
        System::Timer(m_dispatcher).sleep(std::chrono::milliseconds(P2P_DEFAULT_CONNECTION_TIMEOUT));
        interrupt_object(connectionContext);
      });
      connection = std::move(connectionContext.get());
    } catch (const System::InterruptedException&) {
      logger(DEBUGGING) << "Connection to " << address << " timed out";
      return false;
    }

    P2pConnectionContext ctx(m_dispatcher, logger.getLogger(), std::move(connection));
    ctx.m_connection_id = ++m_lastConnectionId;
    ctx.m_remote = address;
    ctx.m_started = time(nullptr);

    try {
      System::Context<bool> handshakeContext(m_dispatcher, [&] {
        LevinProtocol proto(ctx.connection, [](uint32_t command) { return messageLimit(command, false); });
        return handshake(proto, ctx, just_take_peerlist);
      });
      System::Context<> timeoutContext(m_dispatcher, [&] {
        // One timeout for this handshake and two for the ping back from the other side
        System::Timer(m_dispatcher).sleep(std::chrono::milliseconds(P2P_DEFAULT_CONNECTION_TIMEOUT * 3));
        interrupt_object(handshakeContext);
      });
      if (!handshakeContext.get()) {
        return false;
      }
    } catch (const System::InterruptedException&) {
      logger(DEBUGGING) << "Handshake with " << address << " timed out";
      return false;
    }

    if (just_take_peerlist) {
      logger(DEBUGGING, BRIGHT_GREEN) << ctx << "CONNECTION HANDSHAKED OK AND CLOSED.";
      return true;
    }

    const bool isDouble = std::any_of(m_connections.begin(), m_connections.end(), [&](const auto& item) {
      return !item.second.m_is_income && item.second.peerId == ctx.peerId;
    });
    if (isDouble) {
      logger(DEBUGGING) << ctx << "we are connected to this node by another address";
      return false;
    }

    m_peerlist.addWhite({address, ctx.peerId, static_cast<uint64_t>(time(nullptr))});

    if (m_stop) {
      throw System::InterruptedException();
    }

    const net_connection_id id = ctx.m_connection_id;
    P2pConnectionContext& stored = m_connections.emplace(id, std::move(ctx)).first->second;
    m_workingContextGroup.spawn([this, id, &stored] { connectionHandler(id, stored); });
    return true;
  } catch (const System::InterruptedException&) {
    throw;
  } catch (const std::exception& e) {
    logger(DEBUGGING) << "Connection to " << address << " failed: " << e.what();
  }
  return false;
}

size_t NodeServer::get_outgoing_connections_count() const {
  return std::count_if(m_connections.begin(), m_connections.end(), [](const auto& item) { return !item.second.m_is_income; });
}

bool NodeServer::is_peer_used(const PeerlistEntry& peer) const {
  return peer.id == m_peerId || std::any_of(m_connections.begin(), m_connections.end(), [&](const auto& item) {
    const P2pConnectionContext& connection = item.second;
    return connection.peerId == peer.id || (!connection.m_is_income && connection.m_remote == peer.adr);
  });
}

bool NodeServer::is_addr_connected(const NetworkAddress& address) const {
  return std::any_of(m_connections.begin(), m_connections.end(), [&](const auto& item) {
    return !item.second.m_is_income && item.second.m_remote == address;
  });
}

// A dead address takes five seconds, so they are tried side by side.
void NodeServer::connectToAll(const std::vector<NetworkAddress>& addresses) {
  struct Attempts {
    explicit Attempts(System::Dispatcher& dispatcher) : finished(dispatcher) {}
    System::Event finished;
    size_t left = 0;
  };
  // When the node stops, the one who waits here may leave before the attempts do
  const auto attempts = std::make_shared<Attempts>(m_dispatcher);
  for (const NetworkAddress& address : addresses) {
    ++attempts->left;
    m_workingContextGroup.spawn([this, address, attempts] {
      try {
        try_to_connect_and_handshake_with_new_peer(address);
      } catch (const System::InterruptedException&) {
      } catch (const std::exception& e) {
        logger(DEBUGGING) << "Connection to " << address << " failed: " << e.what();
      }
      if (--attempts->left == 0) {
        attempts->finished.set();
      }
    });
  }
  if (!addresses.empty()) {
    attempts->finished.wait();
  }
}

bool NodeServer::connect_to_peerlist(const std::vector<NetworkAddress>& peers) {
  std::vector<NetworkAddress> addresses = peers;
  std::erase_if(addresses, [this](const NetworkAddress& address) { return is_addr_connected(address) || isWaiting(address); });
  connectToAll(addresses);
  return !m_stop;
}

bool NodeServer::make_expected_connections_count(bool white_list, size_t expected_connections) {
  for (int round = 0; round < 3 && !m_stop; ++round) {
    const size_t connected = get_outgoing_connections_count();
    std::vector<PeerlistEntry> candidates = white_list ? m_peerlist.white() : m_peerlist.gray();
    std::erase_if(candidates, [this](const PeerlistEntry& peer) { return is_peer_used(peer) || isWaiting(peer.adr) || isBanned(peer.adr.ip); });

    std::vector<NetworkAddress> chosen;
    while (connected + chosen.size() < expected_connections && !candidates.empty()) {
      const size_t index = random_index(std::min<size_t>(candidates.size() - 1, 20));
      chosen.push_back(candidates[index].adr);
      candidates.erase(candidates.begin() + index);
    }
    if (chosen.empty()) {
      break;
    }
    connectToAll(chosen);
  }
  return !m_stop;
}

bool NodeServer::connections_maker() {
  if (!m_exclusive_peers.empty()) {
    return connect_to_peerlist(m_exclusive_peers);
  }

  if (!connect_to_peerlist(m_priority_peers)) {
    return false;
  }

  const auto fromSeeds = [this](bool just_take_peerlist) {
    const size_t start = m_seed_nodes.empty() ? 0 : Crypto::rand<size_t>() % m_seed_nodes.size();
    for (size_t i = 0; i < m_seed_nodes.size() && !m_stop; ++i) {
      const NetworkAddress& seed = m_seed_nodes[(start + i) % m_seed_nodes.size()];
      if (!isWaiting(seed) && try_to_connect_and_handshake_with_new_peer(seed, just_take_peerlist)) {
        logger(DEBUGGING) << (just_take_peerlist ? "The list of nodes is taken from the seed " : "Staying with the seed ") << seed;
        return;
      }
    }
  };
  if (m_peerlist.get_white_peers_count() == 0) {
    fromSeeds(true);
  }

  const size_t total = P2P_DEFAULT_CONNECTIONS_COUNT;
  const size_t white = total * P2P_DEFAULT_WHITELIST_CONNECTIONS_PERCENT / 100;
  if (!make_expected_connections_count(true, white) || !make_expected_connections_count(false, total) ||
      !make_expected_connections_count(true, total)) {
    return false;
  }

  // Nobody from the lists answers. A seed is an ordinary node too: stay with it, otherwise a live seed whose own list is
  // out of date leaves a new node alone forever.
  if (get_outgoing_connections_count() == 0) {
    fromSeeds(false);
  }
  return true;
}

// --------------------------------
// Whom not to talk to
// --------------------------------
void NodeServer::ban(const CryptoNoteConnectionContext& context, const char* reason) {
  if (context.m_remote.ip.isLoopback() && !limits.banLoopback) {
    return;
  }
  const auto now = Clock::now();
  std::erase_if(m_bans, [now](const auto& item) { return item.second <= now; });
  m_bans[context.m_remote.ip] = now + limits.ban;
  logger(INFO, YELLOW) << context << "is not talked to for " << std::chrono::duration_cast<std::chrono::seconds>(limits.ban).count() << " s: " << reason;
}

bool NodeServer::isBanned(const System::IpAddress& ip) {
  const auto it = m_bans.find(ip);
  return it != m_bans.end() && it->second > Clock::now();
}

std::string NodeServer::refuseIncoming(const System::IpAddress& ip) {
  if (isBanned(ip)) {
    return "it broke the protocol recently";
  }
  size_t incoming = 0;
  size_t same = 0;
  for (const auto& [id, connection] : m_connections) {
    if (connection.m_is_income) {
      ++incoming;
      same += connection.m_remote.ip == ip;
    }
  }
  if (incoming >= limits.incoming) {
    return "too many connections";
  }
  return same >= limits.incomingFromAddress ? "too many connections from this address" : "";
}

// --------------------------------
// Contexts
// --------------------------------
void NodeServer::acceptLoop() {
  while (!m_stop) {
    try {
      P2pConnectionContext ctx(m_dispatcher, logger.getLogger(), m_listener.accept());
      const auto [ip, port] = ctx.connection.getPeerAddressAndPort();
      ctx.m_connection_id = ++m_lastConnectionId;
      ctx.m_is_income = true;
      ctx.m_started = time(nullptr);
      ctx.m_remote = {ip, port};

      const std::string refusal = refuseIncoming(ip);
      if (!refusal.empty()) {
        logger(DEBUGGING) << ctx << "refused: " << refusal;
        continue;
      }

      const net_connection_id id = ctx.m_connection_id;
      P2pConnectionContext& stored = m_connections.emplace(id, std::move(ctx)).first->second;
      m_workingContextGroup.spawn([this, id, &stored] { connectionHandler(id, stored); });
    } catch (const System::InterruptedException&) {
      break;
    } catch (const std::exception& e) {
      logger(DEBUGGING) << "Exception in acceptLoop: " << e.what();
      try {
        // Out of sockets, for example. Without a pause this loop would take the whole thread.
        System::Timer(m_dispatcher).sleep(std::chrono::milliseconds(200));
      } catch (const System::InterruptedException&) {
        break;
      }
    }
  }
  logger(DEBUGGING) << "acceptLoop finished";
}

void NodeServer::onIdle() {
  try {
    while (!m_stop) {
      try {
        m_connections_maker_interval.call([this] { return connections_maker(); });
        m_peerlist_store_interval.call([this] { return store_config(); });
      } catch (const System::InterruptedException&) {
        throw;
      } catch (const std::exception& e) {
        logger(DEBUGGING) << "exception in connections_maker: " << e.what();
      }
      m_payload_handler.on_idle();
      m_idleTimer.sleep(std::chrono::seconds(1));
    }
  } catch (const System::InterruptedException&) {
  } catch (const std::exception& e) {
    logger(ERROR) << "Exception in onIdle: " << e.what();
  }
  logger(DEBUGGING) << "onIdle finished";
}

void NodeServer::timeoutLoop() {
  try {
    while (!m_stop) {
      m_timeoutTimer.sleep(limits.checkInterval);
      const auto now = Clock::now();
      for (auto& [id, ctx] : m_connections) {
        const char* reason = nullptr;
        if (ctx.writeDuration(now) > std::chrono::milliseconds(P2P_DEFAULT_INVOKE_TIMEOUT)) {
          reason = "it does not read what we send";
        } else if (ctx.m_is_income && ctx.m_state == CryptoNoteConnectionContext::state_befor_handshake) {
          reason = now - ctx.opened > limits.handshake ? "no handshake" : nullptr;
        } else if (!ctx.handling && now - ctx.lastData > limits.silence) {
          reason = "silence";
        } else if (!ctx.handling && ctx.m_state == CryptoNoteConnectionContext::state_synchronizing && now - ctx.lastData > limits.syncSilence) {
          reason = "the blocks we have asked for do not come";
        }
        if (reason != nullptr) {
          logger(DEBUGGING) << ctx << "closing: " << reason;
          interrupt_object(ctx);
        }
      }
    }
  } catch (const System::InterruptedException&) {
  } catch (const std::exception& e) {
    logger(ERROR) << "Exception in timeoutLoop: " << e.what();
  }
}

void NodeServer::timedSyncLoop() {
  try {
    for (;;) {
      m_timedSyncTimer.sleep(std::chrono::seconds(P2P_DEFAULT_HANDSHAKE_INTERVAL));
      timedSync();
    }
  } catch (const System::InterruptedException&) {
  } catch (const std::exception& e) {
    logger(ERROR) << "Exception in timedSyncLoop: " << e.what();
  }
}

void NodeServer::talk(P2pConnectionContext& ctx) {
  LevinProtocol proto(ctx.connection, [&ctx](uint32_t command) {
    return messageLimit(command, ctx.m_state != CryptoNoteConnectionContext::state_befor_handshake);
  });
  proto.onData([&ctx] { ctx.lastData = Clock::now(); });

  while (ctx.m_state != CryptoNoteConnectionContext::state_shutdown) {
    if (ctx.m_state == CryptoNoteConnectionContext::state_sync_required) {
      ctx.m_state = CryptoNoteConnectionContext::state_synchronizing;
      ctx.lastData = Clock::now();
      m_payload_handler.start_sync(ctx);
    } else if (ctx.m_state == CryptoNoteConnectionContext::state_pool_sync_required) {
      ctx.m_state = CryptoNoteConnectionContext::state_normal;
      m_payload_handler.requestMissingPoolTransactions(ctx);
    }

    LevinProtocol::Command cmd;
    if (!proto.readCommand(cmd)) {
      break;
    }

    ctx.handling = true;
    BinaryArray response;
    bool handled = false;
    int retcode = handleCommand(cmd, response, ctx, handled);
    ctx.handling = false;
    ctx.lastData = Clock::now();

    if (cmd.needReply()) {
      if (!handled) {
        retcode = static_cast<int32_t>(LevinError::ERROR_CONNECTION_HANDLER_NOT_DEFINED);
        response.clear();
      }
      ctx.pushMessage({P2pMessage::REPLY, cmd.command, std::move(response), retcode});
    }
  }
}

void NodeServer::connectionHandler(net_connection_id connectionId, P2pConnectionContext& ctx) {
  // This inner context is necessary in order to stop connection handler at any moment
  System::Context<> context(m_dispatcher, [this, connectionId, &ctx] {
    System::Context<> writeContext(m_dispatcher, [this, &ctx] { writeHandler(ctx); });
    std::string violation;

    try {
      m_payload_handler.onConnectionOpened(ctx);
      talk(ctx);
    } catch (const System::InterruptedException&) {
      logger(DEBUGGING) << ctx << "connection is interrupted";
    } catch (const ProtocolViolation& e) {
      violation = e.what();
    } catch (const std::exception& e) {
      logger(DEBUGGING) << ctx << "Exception in connectionHandler: " << e.what();
    }

    if (!violation.empty() || ctx.m_misbehaved) {
      ban(ctx, violation.empty() ? "wrong data" : violation.c_str());
    } else if (ctx.m_another_branch && !ctx.m_is_income) {
      m_failures[ctx.m_remote] = {8, Clock::now()};
    }
    if (ctx.m_another_rules) {
      const auto now = Clock::now();
      std::erase_if(m_oldPrograms, [now](const auto& item) { return item.second <= now; });
      if (m_oldPrograms.size() < 1000) {
        m_oldPrograms[ctx.peerId] = now + limits.ban;
      }
    }

    interrupt_object(ctx);
    interrupt_object(writeContext);
    writeContext.get();

    m_payload_handler.onConnectionClosed(ctx);
    logger(DEBUGGING) << ctx << "closed";
    m_connections.erase(connectionId);
  });

  ctx.context = &context;
  try {
    context.get();
  } catch (const System::InterruptedException&) {
    logger(DEBUGGING) << "connectionHandler() is interrupted";
  }
}

void NodeServer::writeHandler(P2pConnectionContext& ctx) {
  try {
    LevinProtocol proto(ctx.connection, [](uint32_t) { return 0; });
    for (;;) {
      const auto messages = ctx.popBuffer();
      if (messages.empty()) {
        break;
      }
      for (const P2pMessage& message : messages) {
        logger(TRACE) << ctx << "MSG " << message.type << ':' << message.command;
        if (message.type == P2pMessage::REPLY) {
          proto.sendReply(message.command, message.buffer, message.returnCode);
        } else {
          proto.sendMessage(message.command, message.buffer, message.type == P2pMessage::COMMAND);
        }
      }
    }
  } catch (const System::InterruptedException&) {
  } catch (const std::exception& e) {
    logger(DEBUGGING) << ctx << "error during write: " << e.what();
    interrupt_object(ctx);  // stop connection on write error
  }
}

template <typename T>
void NodeServer::interrupt_object(T& obj) {
  try {
    obj.interrupt();
  } catch (const std::exception& e) {
    logger(WARNING) << "interrupt() throws exception: " << e.what();
  }
}

// --------------------------------
// Console
// --------------------------------
bool NodeServer::log_peerlist() {
  std::cout << std::endl << green << "Peerlist white:" << grey << std::endl << print_peerlist_to_string(m_peerlist.white()) << std::endl;
  std::cout << std::endl << khaki << "Peerlist gray:" << grey << std::endl << print_peerlist_to_string(m_peerlist.gray()) << std::endl;
  return true;
}

bool NodeServer::log_alive() {
  std::cout << std::endl << lime << "Active peers:" << std::endl << green << std::endl << print_peerlist_to_string(m_peerlist.white()) << grey
            << std::endl;
  return true;
}

}  // namespace CryptoNote
