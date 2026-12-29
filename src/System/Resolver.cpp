#include "Resolver.h"

#include <algorithm>
#include <memory>
#include <stdexcept>

#include "NativeAddress.h"
#ifndef _WIN32
#include <netdb.h>
#endif

namespace System {

std::vector<IpAddress> resolve(const std::string& host) {
  if (const auto address = IpAddress::parse(host)) {
    return {*address};
  }

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo* found = nullptr;
  const int error = getaddrinfo(host.c_str(), nullptr, &hints, &found);
  if (error != 0) {
    throw std::runtime_error("cannot find the address of '" + host + "', error " + std::to_string(error));
  }
  const std::unique_ptr<addrinfo, void (*)(addrinfo*)> guard(found, [](addrinfo* list) { freeaddrinfo(list); });

  std::vector<IpAddress> addresses;
  for (const addrinfo* item = found; item != nullptr; item = item->ai_next) {
    if (item->ai_family != AF_INET && item->ai_family != AF_INET6) {
      continue;
    }
    sockaddr_storage storage{};
    std::memcpy(&storage, item->ai_addr, item->ai_addrlen);
    const IpAddress address = fromNative(storage).first;
    if (std::find(addresses.begin(), addresses.end(), address) == addresses.end()) {
      addresses.push_back(address);
    }
  }
  if (addresses.empty()) {
    throw std::runtime_error("'" + host + "' has no address");
  }

  // "localhost" is ::1 first, but our RPC listens on 127.0.0.1, and Windows takes two seconds to refuse a connection.
  std::stable_partition(addresses.begin(), addresses.end(), [](const IpAddress& address) { return address.isLoopback() && address.isV4(); });
  return addresses;
}

}
