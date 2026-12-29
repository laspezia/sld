#include "IpAddress.h"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace System {

namespace {

constexpr IpAddress::Bytes V4_PREFIX = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 0};
constexpr size_t V4_OFFSET = 12;

// Strict: four decimal numbers without leading zeros, which some programs read as octal.
std::optional<uint32_t> parseV4(std::string_view text) {
  uint32_t result = 0;
  for (int i = 0; i < 4; ++i) {
    if (i != 0) {
      if (text.empty() || text.front() != '.') {
        return std::nullopt;
      }
      text.remove_prefix(1);
    }
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    const size_t length = static_cast<size_t>(end - text.data());
    if (error != std::errc() || value > 255 || length > 3 || (length > 1 && text.front() == '0')) {
      return std::nullopt;
    }
    result = result << 8 | value;
    text.remove_prefix(length);
  }
  return text.empty() ? std::optional<uint32_t>(result) : std::nullopt;
}

// Colon-separated groups, the last one may be a dotted IPv4. Returns the number of bytes.
std::optional<size_t> parseGroups(std::string_view text, uint8_t* out, size_t room) {
  size_t written = 0;
  if (text.empty()) {
    return written;
  }
  for (;;) {
    const size_t colon = text.find(':');
    const std::string_view group = text.substr(0, colon);
    if (colon == std::string_view::npos && group.find('.') != std::string_view::npos) {
      const auto v4 = parseV4(group);
      if (!v4 || written + 4 > room) {
        return std::nullopt;
      }
      for (int shift = 24; shift >= 0; shift -= 8) {
        out[written++] = static_cast<uint8_t>(*v4 >> shift);
      }
      return written;
    }

    unsigned value = 0;
    const auto [end, error] = std::from_chars(group.data(), group.data() + group.size(), value, 16);
    if (group.empty() || group.size() > 4 || error != std::errc() || end != group.data() + group.size() || written + 2 > room) {
      return std::nullopt;
    }
    out[written++] = static_cast<uint8_t>(value >> 8);
    out[written++] = static_cast<uint8_t>(value);
    if (colon == std::string_view::npos) {
      return written;
    }
    text.remove_prefix(colon + 1);
  }
}

}

IpAddress IpAddress::fromV4(uint32_t value) {
  Bytes bytes = V4_PREFIX;
  for (int i = 0; i < 4; ++i) {
    bytes[V4_OFFSET + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
  }
  return IpAddress(bytes);
}

std::optional<IpAddress> IpAddress::parse(std::string_view text) {
  if (text.find(':') == std::string_view::npos) {
    const auto v4 = parseV4(text);
    return v4 ? std::optional<IpAddress>(fromV4(*v4)) : std::nullopt;
  }

  Bytes bytes{};
  const size_t gap = text.find("::");
  if (gap == std::string_view::npos) {
    const auto length = parseGroups(text, bytes.data(), bytes.size());
    return length == bytes.size() ? std::optional<IpAddress>(IpAddress(bytes)) : std::nullopt;
  }

  Bytes tail{};
  const auto head = parseGroups(text.substr(0, gap), bytes.data(), bytes.size());
  const auto rest = parseGroups(text.substr(gap + 2), tail.data(), tail.size());
  // The gap stands for at least one group.
  if (!head || !rest || *head + *rest > bytes.size() - 2 || text.substr(0, gap).find('.') != std::string_view::npos) {
    return std::nullopt;
  }
  std::copy_n(tail.begin(), *rest, bytes.end() - *rest);
  return IpAddress(bytes);
}

bool IpAddress::isV4() const {
  return std::equal(V4_PREFIX.begin(), V4_PREFIX.begin() + V4_OFFSET, m_bytes.begin());
}

uint32_t IpAddress::v4() const {
  uint32_t value = 0;
  for (size_t i = V4_OFFSET; i < m_bytes.size(); ++i) {
    value = value << 8 | m_bytes[i];
  }
  return value;
}

bool IpAddress::isAny() const {
  return *this == IpAddress() || *this == fromV4(0);
}

bool IpAddress::isLoopback() const {
  static const IpAddress loopback = *parse("::1");
  return isV4() ? v4() >> 24 == 127 : *this == loopback;
}

bool IpAddress::isPrivate() const {
  if (isV4()) {
    const uint32_t value = v4();
    return value >> 24 == 10 ||            // 10.0.0.0/8
      value >> 20 == (172 << 4 | 1) ||     // 172.16.0.0/12
      value >> 16 == (192 << 8 | 168) ||   // 192.168.0.0/16
      value >> 22 == (100 << 2 | 1) ||     // 100.64.0.0/10, behind the address translation of a provider
      value >> 16 == (169 << 8 | 254);     // 169.254.0.0/16, link-local
  }
  return (m_bytes[0] & 0xfe) == 0xfc ||                        // fc00::/7
    (m_bytes[0] == 0xfe && (m_bytes[1] & 0xc0) == 0x80);       // fe80::/10, link-local
}

std::string IpAddress::toString() const {
  if (isV4()) {
    const uint32_t value = v4();
    return std::to_string(value >> 24) + '.' + std::to_string(value >> 16 & 255) + '.' + std::to_string(value >> 8 & 255) + '.' +
      std::to_string(value & 255);
  }

  // RFC 5952: the longest run of zero groups becomes ::, the first of equal ones, a single zero stays.
  std::array<unsigned, 8> groups;
  for (size_t i = 0; i < groups.size(); ++i) {
    groups[i] = m_bytes[2 * i] << 8 | m_bytes[2 * i + 1];
  }
  size_t gap = groups.size();
  size_t gapLength = 1;
  for (size_t i = 0; i < groups.size(); ++i) {
    size_t length = 0;
    while (i + length < groups.size() && groups[i + length] == 0) {
      ++length;
    }
    if (length > gapLength) {
      gap = i;
      gapLength = length;
    }
  }

  std::string text;
  for (size_t i = 0; i < groups.size(); ++i) {
    if (i == gap) {
      text += "::";
      i += gapLength - 1;
      continue;
    }
    if (!text.empty() && text.back() != ':') {
      text += ':';
    }
    char digits[4];
    const auto [end, error] = std::to_chars(digits, digits + sizeof digits, groups[i], 16);
    text.append(digits, end);
  }
  return text;
}

std::string endpointToString(const IpAddress& address, uint32_t port) {
  const std::string text = address.toString();
  return (address.isV4() ? text : '[' + text + ']') + ':' + std::to_string(port);
}

std::optional<HostAndPort> parseHostAndPort(std::string_view text) {
  const size_t colon = text.rfind(':');
  if (colon == std::string_view::npos || colon == 0) {
    return std::nullopt;
  }

  std::string_view host = text.substr(0, colon);
  const std::string_view port = text.substr(colon + 1);
  uint16_t number = 0;
  const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), number);
  if (error != std::errc() || end != port.data() + port.size() || number == 0) {
    return std::nullopt;
  }

  if (host.front() == '[') {
    if (host.size() < 3 || host.back() != ']') {
      return std::nullopt;
    }
    host = host.substr(1, host.size() - 2);
    if (host.find(':') == std::string_view::npos || !IpAddress::parse(host)) {
      return std::nullopt;
    }
  } else if (host.find_first_of(":[]") != std::string_view::npos) {
    return std::nullopt;
  } else if (host.find_first_not_of("0123456789.") == std::string_view::npos && !IpAddress::parse(host)) {
    return std::nullopt;  // a mistyped address, not a name
  }

  return HostAndPort{std::string(host), number};
}

size_t IpAddressHash::operator()(const IpAddress& address) const {
  uint64_t halves[2];
  std::memcpy(halves, address.bytes().data(), sizeof halves);
  return static_cast<size_t>(halves[0] * 0x9E3779B97F4A7C15ull ^ halves[1] * 0xC2B2AE3D27D4EB4Full);
}

}
