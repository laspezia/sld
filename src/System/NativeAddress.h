// Addresses of the operating system's sockets. Only for the implementations of sockets.
#pragma once

#include <cstring>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "IpAddress.h"

namespace System {

struct NativeAddress {
  sockaddr_storage storage;
#ifdef _WIN32
  int size;
#else
  socklen_t size;
#endif

  sockaddr* get() { return reinterpret_cast<sockaddr*>(&storage); }
  int family() const { return storage.ss_family; }
};

inline NativeAddress toNative(const IpAddress& address, uint16_t port) {
  NativeAddress native;
  std::memset(&native, 0, sizeof native);
  if (address.isV4()) {
    auto& data = reinterpret_cast<sockaddr_in&>(native.storage);
    data.sin_family = AF_INET;
    data.sin_port = htons(port);
    data.sin_addr.s_addr = htonl(address.v4());
    native.size = sizeof data;
  } else {
    auto& data = reinterpret_cast<sockaddr_in6&>(native.storage);
    data.sin6_family = AF_INET6;
    data.sin6_port = htons(port);
    std::memcpy(&data.sin6_addr, address.bytes().data(), address.bytes().size());
    native.size = sizeof data;
  }
  return native;
}

inline std::pair<IpAddress, uint16_t> fromNative(const sockaddr_storage& storage) {
  if (storage.ss_family == AF_INET) {
    const auto& data = reinterpret_cast<const sockaddr_in&>(storage);
    return {IpAddress::fromV4(ntohl(data.sin_addr.s_addr)), ntohs(data.sin_port)};
  }
  const auto& data = reinterpret_cast<const sockaddr_in6&>(storage);
  IpAddress::Bytes bytes;
  std::memcpy(bytes.data(), &data.sin6_addr, bytes.size());
  return {IpAddress(bytes), ntohs(data.sin6_port)};
}

// The socket on :: takes IPv4 connections too. Linux does so by default, Windows does not.
template <typename Socket>
bool acceptBothFamilies(Socket socket) {
#ifdef _WIN32
  const DWORD only = 0;
#else
  const int only = 0;
#endif
  return setsockopt(socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&only), sizeof only) == 0;
}

}
