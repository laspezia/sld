// The messages nodes exchange about themselves and each other.
#pragma once

#include <string>
#include <vector>

#include "P2pProtocolTypes.h"

#include "crypto/crypto.h"
#include "CryptoNoteConfig.h"
#include "CryptoNoteCore/CryptoNoteSerialization.h"
#include "Serialization/ISerializer.h"
#include "Serialization/SerializationOverloads.h"

namespace CryptoNote {

inline constexpr uint32_t P2P_COMMANDS_POOL_BASE = 1000;

enum P2PProtocolVersion : uint8_t {
  V0 = 0,
  V1 = 1,
  CURRENT = V1
};

inline bool serialize(NetworkId& id, Common::StringView name, ISerializer& s) {
  return s.binary(id.bytes.data(), id.bytes.size(), name);
}

struct basic_node_data {
  NetworkId network_id;
  uint8_t version;
  uint64_t local_time;
  uint32_t my_port;
  PeerIdType peer_id;

  void serialize(ISerializer& s) {
    KV_MEMBER(network_id)
    if (s.type() == ISerializer::INPUT) {
      version = 0;
    }
    KV_MEMBER(version)
    KV_MEMBER(peer_id)
    KV_MEMBER(local_time)
    KV_MEMBER(my_port)
  }
};

struct CORE_SYNC_DATA {
  uint32_t current_height;
  Crypto::Hash top_id;

  void serialize(ISerializer& s) {
    KV_MEMBER(current_height)
    KV_MEMBER(top_id)
  }
};

void serializePeers(std::vector<PeerlistEntry>& peers, ISerializer& s);

struct COMMAND_HANDSHAKE {
  enum { ID = P2P_COMMANDS_POOL_BASE + 1 };

  struct request {
    basic_node_data node_data;
    CORE_SYNC_DATA payload_data;

    void serialize(ISerializer& s) {
      KV_MEMBER(node_data)
      KV_MEMBER(payload_data)
    }
  };

  struct response {
    basic_node_data node_data;
    CORE_SYNC_DATA payload_data;
    std::vector<PeerlistEntry> peers;

    void serialize(ISerializer& s) {
      KV_MEMBER(node_data)
      KV_MEMBER(payload_data)
      serializePeers(peers, s);
    }
  };
};

struct COMMAND_TIMED_SYNC {
  enum { ID = P2P_COMMANDS_POOL_BASE + 2 };

  struct request {
    CORE_SYNC_DATA payload_data;

    void serialize(ISerializer& s) {
      KV_MEMBER(payload_data)
    }
  };

  struct response {
    uint64_t local_time;
    CORE_SYNC_DATA payload_data;
    std::vector<PeerlistEntry> peers;

    void serialize(ISerializer& s) {
      KV_MEMBER(local_time)
      KV_MEMBER(payload_data)
      serializePeers(peers, s);
    }
  };
};

// The question a node asks by a connection of its own: is the one who came to us really reachable at the named port.
struct COMMAND_PING {
  enum { ID = P2P_COMMANDS_POOL_BASE + 3 };

  static constexpr const char* STATUS_OK = "OK";

  struct request {
    void serialize(ISerializer& s) {}
  };

  struct response {
    std::string status;
    PeerIdType peer_id;

    void serialize(ISerializer& s) {
      KV_MEMBER(status)
      KV_MEMBER(peer_id)
    }
  };
};

}
