// Addresses of both families as text, as bytes and as nodes.
#include "check.h"

#include <string>
#include <utility>

#include "System/IpAddress.h"

using System::IpAddress;

namespace {

std::string again(const char* text) {
  const auto address = IpAddress::parse(text);
  return address ? address->toString() : "-";
}

bool isPrivate(const char* text) { return IpAddress::parse(text)->isPrivate(); }

}  // namespace

TEST("addresses are read and written") {
  const std::pair<const char*, const char*> cases[] = {
    {"192.0.2.1", "192.0.2.1"}, {"0.0.0.0", "0.0.0.0"}, {"255.255.255.255", "255.255.255.255"}, {"::", "::"}, {"::1", "::1"}, {"1::", "1::"},
    {"2001:DB8::1", "2001:db8::1"}, {"2001:db8:0:0:1:0:0:1", "2001:db8::1:0:0:1"}, {"2001:db8:0:1:1:1:1:1", "2001:db8:0:1:1:1:1:1"},
    {"1:0:0:2:0:0:0:3", "1:0:0:2::3"}, {"0:0:0:0:0:0:0:0", "::"}, {"1:2:3:4:5:6:7::", "1:2:3:4:5:6:7:0"}, {"::2:3:4:5:6:7:8", "0:2:3:4:5:6:7:8"},
    {"::ffff:192.0.2.1", "192.0.2.1"}, {"::ffff:c000:201", "192.0.2.1"}, {"64:ff9b::192.0.2.33", "64:ff9b::c000:221"},
    {"200:1234:5678:9abc:def0:1234:5678:9abc", "200:1234:5678:9abc:def0:1234:5678:9abc"},
  };
  for (const auto& [text, expected] : cases) {
    CHECK(again(text) == expected);
    CHECK(again(expected) == expected);
  }
}

TEST("what is not an address is refused") {
  for (const char* text : {"", "1", "1.2.3", "1.2.3.4.5", "1.2.3.256", "1.2.3.04", "1.2.3.", ".1.2.3", "1.2.3.4 ", " 1.2.3.4", "+1.2.3.4", "-1.2.3.4", "a.b.c.d",
         ":", ":::", "1:", ":1", "1::2::3", "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8:9", "1:2:3:4:5:6:7:8::", "::1:2:3:4:5:6:7:8", "12345::", "g::", "1.2.3.4::",
         "::1.2.3", "::1.2.3.4:5", "1:2:3:4:5:6:7:1.2.3.4", "[::1]", "fe80::1%4", "0x1::"}) {
    CHECK(!IpAddress::parse(text));
  }
}

TEST("families and kinds are told apart") {
  CHECK(IpAddress::fromV4(0xC0000201) == *IpAddress::parse("192.0.2.1"));
  CHECK(IpAddress::parse("192.0.2.1")->v4() == 0xC0000201);
  CHECK(IpAddress::parse("192.0.2.1")->isV4() && !IpAddress::parse("2001:db8::1")->isV4() && !IpAddress().isV4());
  CHECK(IpAddress().isAny() && IpAddress::fromV4(0).isAny() && !IpAddress::parse("::1")->isAny());
  CHECK(IpAddress::parse("127.9.9.9")->isLoopback() && IpAddress::parse("::1")->isLoopback() && !IpAddress::parse("128.0.0.1")->isLoopback());

  for (const char* text : {"10.0.0.1", "10.255.255.255", "172.16.0.1", "172.31.255.255", "192.168.1.10", "100.64.0.1", "100.127.255.255", "169.254.1.1",
         "fc00::1", "fdff::1", "fe80::1", "febf::1"}) {
    CHECK(isPrivate(text));
  }
  for (const char* text : {"9.255.255.255", "11.0.0.1", "172.15.255.255", "172.32.0.1", "192.167.255.255", "192.169.0.1", "100.63.255.255", "100.128.0.1",
         "2001:db8::1", "200::1", "fec0::1", "fb00::1", "8.8.8.8"}) {
    CHECK(!isPrivate(text));
  }
}

TEST("a node is a host and a port") {
  const auto read = [](const char* text) {
    const auto node = System::parseHostAndPort(text);
    return node ? node->host + ' ' + std::to_string(node->port) : "-";
  };
  CHECK(read("192.0.2.1:33711") == "192.0.2.1 33711");
  CHECK(read("[2001:db8::1]:33711") == "2001:db8::1 33711");
  CHECK(read("node.example:1") == "node.example 1");
  CHECK(read("s1_soldo:65535") == "s1_soldo 65535");
  for (const char* text : {"", ":", "a", "a:", ":1", "a:0", "a:65536", "a:1x", "a:-1", "a: 1", "2001:db8::1:33711", "::1", "[::1]", "[::1]33711", "[]:1", "[a]:1",
         "[1.2.3.4]:1", "1.2.3:4", "1.2.3.999:4", "a:b:1", "[::1:1"}) {
    CHECK(read(text) == "-");
  }
  CHECK(System::endpointToString(*IpAddress::parse("::1"), 5) == "[::1]:5");
  CHECK(System::endpointToString(*IpAddress::parse("1.2.3.4"), 5) == "1.2.3.4:5");
}

int main() { return check::run(); }
