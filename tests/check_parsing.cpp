// What a peer sends is untrusted: malformed input must end in an exception, never in a bad write or a huge allocation.
#include "check.h"

#include <list>
#include <vector>

#include "Common/JsonValue.h"
#include "Common/MemoryInputStream.h"
#include "Common/StringOutputStream.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"
#include "P2p/LevinProtocol.h"
#include "Serialization/BinaryInputStreamSerializer.h"
#include "Serialization/KVBinaryInputStreamSerializer.h"
#include "Serialization/KVBinaryOutputStreamSerializer.h"
#include "Serialization/SerializationOverloads.h"

using namespace CryptoNote;

namespace {

struct RawIds {
  std::string ids;
  void serialize(ISerializer& s) { s.binary(ids, "block_ids"); }
};

struct IdList {
  std::list<Crypto::Hash> ids;
  void serialize(ISerializer& s) { serializeAsBinary(ids, "block_ids", s); }
};

BinaryArray idsOfSize(size_t bytes) {
  RawIds raw{std::string(bytes, 'x')};
  return LevinProtocol::encode(raw);
}

// A section holding a section holding a section...
std::string nested(size_t depth) {
  std::string body("\x01\x11\x01\x01\x01\x01\x02\x01\x01", 9);
  for (size_t i = 0; i < depth; ++i) {
    body += std::string("\x04\x01" "a" "\x0c", 4);
  }
  body += std::string("\x00", 1);
  return body;
}

void parse(const std::string& text) {
  Common::MemoryInputStream stream(text.data(), text.size());
  KVBinaryInputStreamSerializer serializer(stream);
}

std::string varint(uint64_t value) {
  std::string out;
  while (value >= 0x80) {
    out.push_back(static_cast<char>(value | 0x80));
    value >>= 7;
  }
  out.push_back(static_cast<char>(value));
  return out;
}

}  // namespace

TEST("a whole number of hashes is accepted") {
  NOTIFY_REQUEST_CHAIN::request request;
  CHECK(LevinProtocol::decode(idsOfSize(3 * sizeof(Crypto::Hash)), request));
  CHECK(request.block_ids.size() == 3);
}

TEST("a trailing piece of a hash is refused, vector and list alike") {
  for (size_t bytes : {size_t(1), sizeof(Crypto::Hash) - 1, sizeof(Crypto::Hash) + 1, 5 * sizeof(Crypto::Hash) + 17}) {
    NOTIFY_REQUEST_CHAIN::request request;
    CHECK(!LevinProtocol::decode(idsOfSize(bytes), request));
    IdList list;
    CHECK(!LevinProtocol::decode(idsOfSize(bytes), list));
  }
}

TEST("nesting is limited") {
  CHECK(!check::throws([] { parse(nested(4)); }));
  CHECK(check::throws([] { parse(nested(64)); }));
  CHECK(check::throws([] { parse(nested(100000)); }));
}

TEST("nesting of JSON is limited") {
  CHECK(!check::throws([] { Common::JsonValue::fromString("[[[[1]]]]"); }));
  CHECK(!check::throws([] { Common::JsonValue::fromString("[[],[],[],[]]"); }));
  CHECK(check::throws([] { Common::JsonValue::fromString(std::string(100000, '[')); }));
}

TEST("a declared size larger than the data does not allocate it") {
  const std::string text = varint(uint64_t(1) << 30) + "abc";
  Common::MemoryInputStream arrayStream(text.data(), text.size());
  BinaryInputStreamSerializer arrayReader(arrayStream);
  std::vector<uint64_t> numbers;
  CHECK(check::throws([&] { serialize(numbers, "", arrayReader); }));
  CHECK(numbers.capacity() < 1024 * 1024);

  Common::MemoryInputStream stringStream(text.data(), text.size());
  BinaryInputStreamSerializer stringReader(stringStream);
  std::string value;
  CHECK(check::throws([&] { stringReader(value, ""); }));
  CHECK(value.capacity() < 1024 * 1024);
}

// An array where an object should be, a number where an array should be: a stranger's greeting must not bring the node down.
TEST("a wrong type inside a message is refused") {
  struct Inner {
    uint32_t number = 0;
    std::vector<uint32_t> list;
    void serialize(ISerializer& s) {
      s(number, "number");
      s(list, "list");
    }
  };
  struct Outer {
    Inner inner;
    void serialize(ISerializer& s) { s(inner, "inner"); }
  };
  struct ArrayInstead {
    std::vector<uint32_t> inner{1, 2, 3};
    void serialize(ISerializer& s) { s(inner, "inner"); }
  };
  struct NumberInstead {
    struct Wrong {
      uint32_t number = 1;
      uint32_t list = 5;
      void serialize(ISerializer& s) {
        s(number, "number");
        s(list, "list");
      }
    } inner;
    void serialize(ISerializer& s) { s(inner, "inner"); }
  };
  Outer good;
  good.inner.number = 7;
  good.inner.list = {1, 2};
  Outer read;
  CHECK(LevinProtocol::decode(LevinProtocol::encode(good), read) && read.inner.number == 7 && read.inner.list == good.inner.list);
  ArrayInstead array;
  CHECK(!LevinProtocol::decode(LevinProtocol::encode(array), read));
  NumberInstead number;
  CHECK(!LevinProtocol::decode(LevinProtocol::encode(number), read));
}

int main() {
  return check::run();
}
