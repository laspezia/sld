// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "KVBinaryInputStreamSerializer.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <stdexcept>
#include <Common/StreamTools.h>
#include "KVBinaryCommon.h"

using namespace Common;
using namespace CryptoNote;

namespace {

template <typename T>
T readPod(Common::IInputStream& s) {
  T v;
  read(s, &v, sizeof(T));
  return v;
}

template <typename T, typename JsonT = T>
JsonValue readPodJson(Common::IInputStream& s) {
  JsonValue jv;
  jv = static_cast<JsonT>(readPod<T>(s));
  return jv;
}

template <typename T>
JsonValue readIntegerJson(Common::IInputStream& s) {
  return readPodJson<T, int64_t>(s);
}

size_t readVarint(Common::IInputStream& s) {
  uint8_t b = read<uint8_t>(s);
  uint8_t size_mask = b & PORTABLE_RAW_SIZE_MARK_MASK;
  size_t bytesLeft = 0;

  switch (size_mask){
  case PORTABLE_RAW_SIZE_MARK_BYTE:
    bytesLeft = 0;
    break;
  case PORTABLE_RAW_SIZE_MARK_WORD:
    bytesLeft = 1;
    break;
  case PORTABLE_RAW_SIZE_MARK_DWORD:
    bytesLeft = 3;
    break;
  case PORTABLE_RAW_SIZE_MARK_INT64:
    bytesLeft = 7;
    break;
  }

  size_t value = b;

  for (size_t i = 1; i <= bytesLeft; ++i) {
    size_t n = read<uint8_t>(s);
    value |= n << (i * 8);
  }

  value >>= 2;
  return value;
}

std::string readString(Common::IInputStream& s) {
  auto size = readVarint(s);
  if (size > 100 * 1024 * 1024) {
    throw std::runtime_error("string size is too big");
  }

  // The size comes from the data: read by portions, do not allocate what was only promised.
  const uint64_t PORTION = 64 * 1024;
  std::string str;
  while (str.size() < size) {
    const size_t offset = str.size();
    const size_t portion = static_cast<size_t>(std::min<uint64_t>(PORTION, size - offset));
    str.resize(offset + portion);
    read(s, &str[offset], portion);
  }
  return str;
}

JsonValue readStringJson(Common::IInputStream& s) {
  return JsonValue(readString(s));
}

void readName(Common::IInputStream& s, std::string& name) {
  uint8_t len = readPod<uint8_t>(s);
  if (len) {
    name.resize(len);
    read(s, &name[0], len);
  }
}

// An empty string takes one byte of a message and a hundred of the memory. The biggest honest message, a hundred megabytes of blocks, has less
// than a million of values.
const size_t MAX_VALUES = 2000000;

struct Source {
  Common::IInputStream& stream;
  size_t values = 0;
};

// Our own packets are at most four levels deep. Parsing runs on a dispatcher context whose stack is only 64 KB on Linux,
// so a peer must not be able to choose the depth of the recursion.
const size_t MAX_DEPTH = 16;

JsonValue loadValue(Source& source, uint8_t type, size_t depth);
JsonValue loadSection(Source& source, size_t depth);
JsonValue loadEntry(Source& source, size_t depth);
JsonValue loadArray(Source& source, uint8_t itemType, size_t depth);

void checkDepth(size_t depth) {
  if (depth > MAX_DEPTH) {
    throw std::runtime_error("binary storage is nested too deep");
  }
}


JsonValue loadSection(Source& source, size_t depth) {
  checkDepth(depth);

  JsonValue sec(JsonValue::OBJECT);
  size_t count = readVarint(source.stream);
  std::string name;

  while (count--) {
    readName(source.stream, name);
    sec.insert(name, loadEntry(source, depth));
  }

  return sec;
}

JsonValue loadValue(Source& source, uint8_t type, size_t depth) {
  if (++source.values > MAX_VALUES) {
    throw std::runtime_error("too many values in a message");
  }
  Common::IInputStream& stream = source.stream;
  switch (type) {
  case BIN_KV_SERIALIZE_TYPE_INT64:  return readIntegerJson<int64_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_INT32:  return readIntegerJson<int32_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_INT16:  return readIntegerJson<int16_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_INT8:   return readIntegerJson<int8_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_UINT64: return readIntegerJson<uint64_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_UINT32: return readIntegerJson<uint32_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_UINT16: return readIntegerJson<uint16_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_UINT8:  return readIntegerJson<uint8_t>(stream);
  case BIN_KV_SERIALIZE_TYPE_DOUBLE: return readPodJson<double>(stream);
  case BIN_KV_SERIALIZE_TYPE_BOOL:   return JsonValue(read<uint8_t>(stream) != 0);
  case BIN_KV_SERIALIZE_TYPE_STRING: return readStringJson(stream);
  case BIN_KV_SERIALIZE_TYPE_OBJECT: return loadSection(source, depth + 1);
  case BIN_KV_SERIALIZE_TYPE_ARRAY:  return loadArray(source, type, depth + 1);
  default:
    throw std::runtime_error("Unknown data type");
    break;
  }
}

JsonValue loadEntry(Source& source, size_t depth) {
  uint8_t type = readPod<uint8_t>(source.stream);

  if (type & BIN_KV_SERIALIZE_FLAG_ARRAY) {
    type &= ~BIN_KV_SERIALIZE_FLAG_ARRAY;
    return loadArray(source, type, depth + 1);
  }

  return loadValue(source, type, depth);
}

JsonValue loadArray(Source& source, uint8_t itemType, size_t depth) {
  checkDepth(depth);

  JsonValue arr(JsonValue::ARRAY);
  size_t count = readVarint(source.stream);

  while (count--) {
    arr.pushBack(loadValue(source, itemType, depth));
  }

  return arr;
}


JsonValue parseBinary(Common::IInputStream& stream) {
  auto hdr = readPod<KVBinaryStorageBlockHeader>(stream);

  if (
    hdr.m_signature_a != PORTABLE_STORAGE_SIGNATUREA ||
    hdr.m_signature_b != PORTABLE_STORAGE_SIGNATUREB) {
    throw std::runtime_error("Invalid binary storage signature");
  }

  if (hdr.m_ver != PORTABLE_STORAGE_FORMAT_VER) {
    throw std::runtime_error("Unknown binary storage format version");
  }

  Source source{stream};
  return loadSection(source, 0);
}

}

KVBinaryInputStreamSerializer::KVBinaryInputStreamSerializer(Common::IInputStream& strm) : JsonInputValueSerializer(parseBinary(strm)) {
}

bool KVBinaryInputStreamSerializer::binary(void* value, size_t size, Common::StringView name) {
  std::string str;

  if (!(*this)(str, name)) {
    return false;
  }

  if (str.size() != size) {
    throw std::runtime_error("Binary block size mismatch");
  }

  memcpy(value, str.data(), size);
  return true;
}

bool KVBinaryInputStreamSerializer::binary(std::string& value, Common::StringView name) {
  return (*this)(value, name); // load as string
}

