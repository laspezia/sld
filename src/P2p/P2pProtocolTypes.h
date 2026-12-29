#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <cstring>
#include <ostream>

#include "System/IpAddress.h"

namespace CryptoNote {

using PeerIdType = uint64_t;
using net_connection_id = uint64_t;  // our own numbers, 0 is nobody

// Nodes of other coins of the same family answer on similar ports: this tells them apart.
struct NetworkId {
  std::array<uint8_t, 16> bytes;

  bool operator==(const NetworkId&) const = default;
};

struct NetworkAddress {
  System::IpAddress ip;
  uint16_t port = 0;

  auto operator<=>(const NetworkAddress&) const = default;
};

struct PeerlistEntry {
  NetworkAddress adr;
  PeerIdType id = 0;
  uint64_t last_seen = 0;
};

// How peers are written in messages. All nodes know the first form, the second one goes in a field of its own, and the
// nodes that do not know it pass it by.
#pragma pack(push, 1)
struct WirePeerV4 {
  std::array<uint8_t, 4> ip;
  uint32_t port;
  uint64_t id;
  uint64_t last_seen;
};

struct WirePeerV6 {
  std::array<uint8_t, 16> ip;
  uint32_t port;
  uint64_t id;
  uint64_t last_seen;
};
#pragma pack(pop)

inline std::ostream& operator<<(std::ostream& s, const NetworkAddress& address) {
  return s << System::endpointToString(address.ip, address.port);
}

inline std::ostream& operator<<(std::ostream& s, const NetworkId& id) {
  const char digits[] = "0123456789abcdef";
  for (const uint8_t byte : id.bytes) {
    s << digits[byte >> 4] << digits[byte & 15];
  }
  return s;
}

}
