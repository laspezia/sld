// A node among other nodes: connections, peer lists, and everything that does not depend on blocks.
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <System/Context.h>
#include <System/ContextGroup.h>
#include <System/Dispatcher.h>
#include <System/Event.h>
#include <System/TcpConnection.h>
#include <System/TcpListener.h>
#include <System/Timer.h>

#include "CryptoNoteCore/OnceInInterval.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolHandler.h"
#include "Logging/LoggerRef.h"

#include "ConnectionContext.h"
#include "LevinProtocol.h"
#include "NetNodeCommon.h"
#include "NetNodeConfig.h"
#include "P2pNetworks.h"
#include "P2pProtocolDefinitions.h"
#include "PeerListManager.h"

namespace CryptoNote {

class ISerializer;

struct P2pMessage {
  enum Type { COMMAND, REPLY, NOTIFY };

  Type type;
  uint32_t command;
  BinaryArray buffer;
  int32_t returnCode = 0;
};

struct P2pConnectionContext : public CryptoNoteConnectionContext {
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;

  P2pConnectionContext(System::Dispatcher& dispatcher, Logging::ILogger& log, System::TcpConnection&& conn);
  P2pConnectionContext(P2pConnectionContext&&) = default;

  bool pushMessage(P2pMessage&& msg);
  std::vector<P2pMessage> popBuffer();
  void interrupt();

  Clock::duration writeDuration(TimePoint now) const;

  System::Context<void>* context = nullptr;
  PeerIdType peerId = 0;
  System::TcpConnection connection;

  TimePoint opened = Clock::now();
  TimePoint lastData = Clock::now();
  bool handling = false;  // a received message is being processed, the silence is ours

private:
  Logging::LoggerRef logger;
  TimePoint writeOperationStartTime;
  System::Event queueEvent;
  std::vector<P2pMessage> writeQueue;
  size_t writeQueueSize = 0;
  bool stopped = false;
};

class NodeServer : public IP2pEndpoint {
public:
  NodeServer(System::Dispatcher& dispatcher, CryptoNoteProtocolHandler& payload_handler, Logging::ILogger& log);

  bool init(const NetNodeConfig& config);
  bool run();
  bool deinit();
  bool sendStopSignal();

  uint32_t get_this_peer_port() const { return m_listeningPort; }
  CryptoNoteProtocolHandler& get_payload_object() { return m_payload_handler; }
  PeerlistManager& getPeerlistManager() { return m_peerlist; }
  size_t getOldProgramsCount() const { return m_oldPrograms.size(); }
  virtual uint64_t get_connections_count() override { return m_connections.size(); }
  size_t get_outgoing_connections_count() const;

  // How much a stranger is allowed. The checks make these smaller.
  struct Limits {
    // A home network has one address outside, so several nodes may come from it.
    size_t incoming = 128;
    size_t incomingFromAddress = 8;
    // Who has come must introduce itself.
    std::chrono::milliseconds handshake = std::chrono::seconds(30);
    // Every node answers our question about its height once in P2P_DEFAULT_HANDSHAKE_INTERVAL. Two silent intervals mean
    // that the other side is gone without closing the connection: before, such a connection could hang for days.
    std::chrono::milliseconds silence = std::chrono::seconds(2 * P2P_DEFAULT_HANDSHAKE_INTERVAL + 120);
    std::chrono::milliseconds syncSilence = std::chrono::seconds(180);
    std::chrono::milliseconds ban = std::chrono::minutes(10);
    bool banLoopback = false;
    std::chrono::milliseconds checkInterval = std::chrono::seconds(5);
  };
  Limits limits;

  // Console commands
  bool log_alive();
  bool log_peerlist();

private:
  using Clock = P2pConnectionContext::Clock;
  using Connections = std::unordered_map<net_connection_id, P2pConnectionContext>;

  //----------------- commands of the other side ----------------
  int handleCommand(const LevinProtocol::Command& cmd, BinaryArray& out, P2pConnectionContext& context, bool& handled);
  int handle_handshake(COMMAND_HANDSHAKE::request& arg, COMMAND_HANDSHAKE::response& rsp, P2pConnectionContext& context);
  int handle_timed_sync(COMMAND_TIMED_SYNC::request& arg, COMMAND_TIMED_SYNC::response& rsp, P2pConnectionContext& context);
  int handle_ping(COMMAND_PING::request& arg, COMMAND_PING::response& rsp, P2pConnectionContext& context);
  bool handleTimedSyncResponse(const BinaryArray& in, P2pConnectionContext& context);
  // Whether the node that has come can be reached by the address it names
  void pingBack(const basic_node_data& node, const System::IpAddress& ip);
  bool try_ping(const basic_node_data& node, const NetworkAddress& address);

  //----------------- IP2pEndpoint ----------------
  virtual void relay_notify_to_all(int command, const BinaryArray& data_buff, const net_connection_id* excludeConnection) override;
  virtual bool invoke_notify_to_peer(int command, const BinaryArray& req_buff, const CryptoNoteConnectionContext& context) override;
  virtual void for_each_connection(std::function<void(CryptoNoteConnectionContext&, PeerIdType)> f) override;
  virtual void externalRelayNotifyToAll(int command, const BinaryArray& data_buff) override;

  //----------------- settings ----------------
  bool handleConfig(const NetNodeConfig& config);
  bool append_net_address(std::vector<NetworkAddress>& nodes, const std::string& hostAndPort);
  void listen(const std::string& bindIp, uint16_t port);
  void init_config();
  void serialize(ISerializer& s);
  bool store_config();

  //----------------- outgoing connections ----------------
  bool connections_maker();
  void connectToAll(const std::vector<NetworkAddress>& addresses);
  bool connect_to_peerlist(const std::vector<NetworkAddress>& peers);
  bool make_expected_connections_count(bool white_list, size_t expected_connections);
  bool try_to_connect_and_handshake_with_new_peer(const NetworkAddress& address, bool just_take_peerlist = false);
  bool connectAndHandshake(const NetworkAddress& address, bool just_take_peerlist);
  bool handshake(LevinProtocol& proto, P2pConnectionContext& context, bool just_take_peerlist);
  bool is_peer_used(const PeerlistEntry& peer) const;
  bool is_addr_connected(const NetworkAddress& address) const;

  void rememberPeers(std::vector<PeerlistEntry> peers, uint64_t remoteTime, const CryptoNoteConnectionContext& context);
  basic_node_data get_local_node_data() const;
  void timedSync();
  void forEachConnection(const std::function<void(P2pConnectionContext&)>& action);

  //----------------- whom not to talk to ----------------
  void ban(const CryptoNoteConnectionContext& context, const char* reason);
  bool isBanned(const System::IpAddress& ip);
  bool isWaiting(const NetworkAddress& address) const;
  // Empty: the connection may stay
  std::string refuseIncoming(const System::IpAddress& ip);

  //----------------- contexts ----------------
  void acceptLoop();
  void connectionHandler(net_connection_id connectionId, P2pConnectionContext& connection);
  void talk(P2pConnectionContext& ctx);
  void writeHandler(P2pConnectionContext& ctx);
  void onIdle();
  void timedSyncLoop();
  void timeoutLoop();
  template <typename T> void interrupt_object(T& obj);

  System::Dispatcher& m_dispatcher;
  CryptoNoteProtocolHandler& m_payload_handler;
  Logging::LoggerRef logger;

  System::ContextGroup m_workingContextGroup;
  System::Event m_stopEvent;
  System::Timer m_idleTimer;
  System::Timer m_timeoutTimer;
  System::Timer m_timedSyncTimer;
  System::TcpListener m_listener;
  std::atomic<bool> m_stop{false};

  OnceInInterval m_connections_maker_interval;
  OnceInInterval m_peerlist_store_interval;

  Connections m_connections;
  net_connection_id m_lastConnectionId = 0;
  PeerlistManager m_peerlist;
  PeerIdType m_peerId = 0;
  NetworkId m_network_id = CRYPTONOTE_NETWORK;

  struct Failures {
    uint32_t count = 0;
    Clock::time_point lastTry;
  };
  std::map<NetworkAddress, Failures> m_failures;
  std::map<System::IpAddress, Clock::time_point> m_bans;
  // Old programs that do not know of the fork, by their own numbers: a new one may work at the same address
  std::map<PeerIdType, Clock::time_point> m_oldPrograms;
  size_t m_pingsBack = 0;

  std::string m_config_folder;
  std::string m_p2p_state_filename;
  uint16_t m_listeningPort = 0;
  uint16_t m_external_port = 0;
  bool m_hide_my_port = false;
  std::vector<NetworkAddress> m_priority_peers;
  std::vector<NetworkAddress> m_exclusive_peers;
  std::vector<NetworkAddress> m_seed_nodes;
};

}
