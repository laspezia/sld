// An IPv4 or IPv6 address.
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace System {

// Always sixteen bytes, IPv4 lives in ::ffff:0:0/96 as in a dual-stack socket.
class IpAddress {
public:
  using Bytes = std::array<uint8_t, 16>;

  IpAddress() = default;  // ::, any address
  explicit IpAddress(const Bytes& bytes) : m_bytes(bytes) {}

  // 192.0.2.1 is 0xC0000201
  static IpAddress fromV4(uint32_t value);
  // Without brackets and scope
  static std::optional<IpAddress> parse(std::string_view text);

  bool isV4() const;
  uint32_t v4() const;
  const Bytes& bytes() const { return m_bytes; }

  bool isAny() const;
  bool isLoopback() const;
  // Not reachable from the internet: home and provider networks, link-local
  bool isPrivate() const;

  std::string toString() const;

  auto operator<=>(const IpAddress&) const = default;

private:
  Bytes m_bytes{};
};

// "192.0.2.1:33711" or "[2001:db8::1]:33711"
std::string endpointToString(const IpAddress& address, uint32_t port);

// Splits "host:port" and "[address]:port". Without brackets an IPv6 address cannot be told from its port.
struct HostAndPort {
  std::string host;
  uint16_t port;
};
std::optional<HostAndPort> parseHostAndPort(std::string_view text);

struct IpAddressHash {
  size_t operator()(const IpAddress& address) const;
};

}
