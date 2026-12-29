#include "PeerListManager.h"

#include <algorithm>
#include <stdexcept>

#include "CryptoNoteConfig.h"
#include "P2pProtocolDefinitions.h"
#include "Serialization/SerializationOverloads.h"

namespace CryptoNote {

namespace {

// A node tells of 250 others at most.
constexpr size_t MAX_PEERS_IN_MESSAGE = 1000;

void serializeStored(PeerlistEntry& peer, uint8_t version, ISerializer& s) {
  uint32_t port = peer.adr.port;
  if (version == 1) {
    uint32_t ip = 0;
    s(ip, "ip");
    // The four bytes in the order of the address, read as a little-endian number
    peer.adr.ip = System::IpAddress::fromV4(ip << 24 | (ip & 0xff00) << 8 | (ip >> 8 & 0xff00) | ip >> 24);
  } else {
    System::IpAddress::Bytes bytes = peer.adr.ip.bytes();
    s.binary(bytes.data(), bytes.size(), "ip");
    peer.adr.ip = System::IpAddress(bytes);
  }
  s(port, "port");
  s(peer.id, "id");
  s(peer.last_seen, "last_seen");
  peer.adr.port = port <= UINT16_MAX ? static_cast<uint16_t>(port) : 0;
}

}

void serializePeers(std::vector<PeerlistEntry>& peers, ISerializer& s) {
  std::vector<WirePeerV4> v4;
  std::vector<WirePeerV6> v6;
  if (s.type() == ISerializer::OUTPUT) {
    for (const PeerlistEntry& peer : peers) {
      const auto& bytes = peer.adr.ip.bytes();
      if (peer.adr.ip.isV4()) {
        v4.push_back({{bytes[12], bytes[13], bytes[14], bytes[15]}, peer.adr.port, peer.id, peer.last_seen});
      } else {
        v6.push_back({bytes, peer.adr.port, peer.id, peer.last_seen});
      }
    }
    serializeAsBinary(v4, "local_peerlist", s);
    if (!v6.empty()) {
      serializeAsBinary(v6, "local_peerlist_v6", s);
    }
    return;
  }

  serializeAsBinary(v4, "local_peerlist", s);
  serializeAsBinary(v6, "local_peerlist_v6", s);
  if (v4.size() + v6.size() > MAX_PEERS_IN_MESSAGE) {
    throw std::runtime_error("too many peers in one message");
  }

  peers.clear();
  const auto add = [&](const System::IpAddress& ip, uint32_t port, uint64_t id, uint64_t seen) {
    if (port != 0 && port <= UINT16_MAX) {
      peers.push_back({{ip, static_cast<uint16_t>(port)}, id, seen});
    }
  };
  for (const WirePeerV4& peer : v4) {
    add(System::IpAddress::fromV4(peer.ip[0] << 24 | peer.ip[1] << 16 | peer.ip[2] << 8 | peer.ip[3]), peer.port, peer.id, peer.last_seen);
  }
  for (const WirePeerV6& peer : v6) {
    add(System::IpAddress(peer.ip), peer.port, peer.id, peer.last_seen);
  }
}

std::vector<PeerlistEntry> PeerlistManager::byTime(const Peers& peers) {
  std::vector<PeerlistEntry> sorted;
  sorted.reserve(peers.size());
  for (const auto& [address, peer] : peers) {
    sorted.push_back(peer);
  }
  std::stable_sort(sorted.begin(), sorted.end(), [](const PeerlistEntry& a, const PeerlistEntry& b) { return a.last_seen > b.last_seen; });
  return sorted;
}

void PeerlistManager::trim(Peers& peers, size_t limit) {
  while (peers.size() > limit) {
    peers.erase(std::min_element(peers.begin(), peers.end(), [](const auto& a, const auto& b) { return a.second.last_seen < b.second.last_seen; }));
  }
}

void PeerlistManager::addManually(const PeerlistEntry& peer) {
  m_white[peer.adr] = peer;
  m_gray.erase(peer.adr);
}

void PeerlistManager::addWhite(const PeerlistEntry& peer) {
  if (peer.adr.ip.isLoopback() || peer.adr.ip.isAny() || peer.adr.port == 0) {
    return;
  }
  m_white[peer.adr] = peer;
  m_gray.erase(peer.adr);
  trim(m_white, P2P_LOCAL_WHITE_PEERLIST_LIMIT);
}

void PeerlistManager::merge(const std::vector<PeerlistEntry>& peers, const System::IpAddress& from) {
  const bool atHome = m_allowPrivate || from.isPrivate() || from.isLoopback();
  for (const PeerlistEntry& peer : peers) {
    if (peer.adr.ip.isLoopback() || peer.adr.ip.isAny() || peer.adr.port == 0 || (peer.adr.ip.isPrivate() && !atHome)) {
      continue;
    }
    if (m_white.contains(peer.adr)) {
      continue;
    }
    PeerlistEntry& known = m_gray[peer.adr];
    if (known.last_seen <= peer.last_seen) {
      known = peer;
    }
  }
  trim(m_gray, P2P_LOCAL_GRAY_PEERLIST_LIMIT);
}

void PeerlistManager::remove(const NetworkAddress& address) {
  m_white.erase(address);
  m_gray.erase(address);
}

std::vector<PeerlistEntry> PeerlistManager::tell(const System::IpAddress& to, size_t count) const {
  const bool atHome = to.isPrivate() || to.isLoopback();
  std::vector<PeerlistEntry> peers = byTime(m_white);
  std::erase_if(peers, [atHome](const PeerlistEntry& peer) {
    return peer.last_seen == 0 || peer.adr.ip.isLoopback() || (peer.adr.ip.isPrivate() && !atHome);
  });
  if (peers.size() > count) {
    peers.resize(count);
  }
  return peers;
}

void PeerlistManager::serialize(ISerializer& s) {
  uint8_t version = 2;  // 1: IPv4 only
  s(version, "version");
  if (version != 1 && version != 2) {
    throw std::runtime_error("unknown version of the peer list");
  }

  for (Peers* peers : {&m_white, &m_gray}) {
    size_t count = peers->size();
    s.beginArray(count, peers == &m_white ? Common::StringView("whitelist") : Common::StringView("graylist"));
    if (s.type() == ISerializer::OUTPUT) {
      for (auto& [address, peer] : *peers) {
        serializeStored(peer, version, s);
      }
    } else {
      peers->clear();
      while (count--) {
        PeerlistEntry peer;
        serializeStored(peer, version, s);
        if (peer.adr.port != 0) {
          (*peers)[peer.adr] = peer;
        }
      }
    }
    s.endArray();
  }
}

}
