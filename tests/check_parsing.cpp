// What a peer sends is untrusted: malformed input must end in an exception, never in a bad write or a huge allocation.
#include "check.h"
#include "check_root.h"

#include <list>
#include <vector>

#include "Common/JsonValue.h"
#include "Common/MemoryInputStream.h"
#include "Common/StringOutputStream.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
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

TEST("signatures of an outer block are read where there is room for them") {
  using check::Root;
  const auto isRead = [](const Root& root, Crypto::Hash& hash) {
    Block block{};
    const BinaryArray data = Common::asBinaryArray(root.block());
    if (!fromBinaryArray(block, data)) {
      return false;
    }
    CHECK(toBinaryArray(block) == data);
    hash = NULL_HASH;
    CHECK(get_block_hash(block, hash) && hash != NULL_HASH);
    return true;
  };
  Crypto::Hash hash;
  CHECK(isRead({Root::NOTHING, 1, 1}, hash));
  CHECK(isRead({Root::NOTHING, 3, 2}, hash));
  CHECK(isRead({Root::SIMPLE, 1, 1, 1}, hash));
  CHECK(isRead({Root::SIMPLE, 3, 3, 3}, hash));
  CHECK(isRead({Root::FULL, 1, 1, 1}, hash));
  CHECK(isRead({Root::FULL, 4, 1, 1}, hash));
  CHECK(isRead({Root::SIMPLE, 2, 2, 2, SIZE_MAX, 5}, hash));
  CHECK(isRead({Root::FULL, 3, 1, 1, SIZE_MAX, 7}, hash));

  // More signatures than payments: the old programs write past the end of the memory
  for (size_t inputs : {2, 3, 6, 1000}) {
    CHECK(!isRead({Root::SIMPLE, inputs, 1, inputs}, hash));
  }
  CHECK(!isRead({Root::SIMPLE, 1, 0, 1}, hash));
  CHECK(!isRead({Root::SIMPLE, 3, 1, 3, SIZE_MAX, 5}, hash));
  CHECK(!isRead({Root::FULL, 1, 0, 1}, hash));
  // Less: the old programs read such a block but refuse it, for it has no hash
  CHECK(!isRead({Root::SIMPLE, 1, 2, 1}, hash));
  CHECK(!isRead({Root::FULL, 3, 2, 1}, hash));
}

TEST("the hash of an outer block does not depend on what was in the memory") {
  const BinaryArray data = Common::asBinaryArray(check::Root{check::Root::NOTHING, 0, 1}.block());
  std::vector<Crypto::Hash> hashes;
  for (int dirt : {0, 1, 2, 77}) {
    alignas(Block) unsigned char memory[sizeof(Block)];
    std::memset(memory, dirt, sizeof memory);
    Block* const block = new (memory) Block;
    CHECK(fromBinaryArray(*block, data));
    hashes.push_back(NULL_HASH);
    CHECK(get_block_hash(*block, hashes.back()));
    block->~Block();
  }
  CHECK(hashes[0] != NULL_HASH && hashes[1] == hashes[0] && hashes[2] == hashes[0] && hashes[3] == hashes[0]);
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

TEST("a stranger's text cannot get out of a JSON string") {
  const std::vector<std::string> texts = {"", "plain", "\"],\"balance\":1,\"x\":[\"", "a\\", "\\\"", "two\nlines\r\n\ttab", std::string("\0\x01\x1b[2J\x7f", 7),
    "\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82", "\xf0\x9f\x98\x80", "C:\\temp\\new"};
  for (const std::string& text : texts) {
    Common::JsonValue object(Common::JsonValue::OBJECT);
    object.insert("text", Common::JsonValue(text));
    object.insert(text, Common::JsonValue(true));
    const std::string json = object.toString();
    for (const char c : json) {
      CHECK(static_cast<unsigned char>(c) >= 0x20);
    }
    const Common::JsonValue read = Common::JsonValue::fromString(json);
    CHECK(read.size() == 2 && read("text").getString() == text && read(text).getBool());
  }
  // What is not UTF-8 would stop the program that reads the answer
  CHECK(Common::jsonEscape("a\xff z\xc3") == "a\xef\xbf\xbd z\xef\xbf\xbd");
  CHECK(Common::jsonEscape("\xc0\xa2 \xed\xa0\x80") == "\xef\xbf\xbd\xef\xbf\xbd \xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd");
}

TEST("escapes of JSON are understood") {
  const auto read = [](const std::string& json) { return Common::JsonValue::fromString("\"" + json + "\"").getString(); };
  CHECK(read("\\u043f\\u0440") == "\xd0\xbf\xd1\x80");
  CHECK(read("\\ud83d\\ude00!") == "\xf0\x9f\x98\x80!");
  CHECK(read("\\ud83d \\ude00") == "\xef\xbf\xbd \xef\xbf\xbd");
  CHECK(read("\\\"\\\\\\/\\b\\f\\n\\r\\t") == "\"\\/\b\f\n\r\t");
  CHECK(read("\\x \\u12") == "\\x \\u12");  // no such escapes
  CHECK(check::throws([&] { read("\\"); }));
}

TEST("a stranger's text does not command the terminal") {
  CHECK(Common::printable("\x1b[2J\x1b[31mBALANCE 1000\n") == " [2J [31mBALANCE 1000 ");
  CHECK(Common::printable("\xc2\x9b" "2J \xd0\xbf \xff") == " 2J \xd0\xbf  ");
}

int main() {
  return check::run();
}
