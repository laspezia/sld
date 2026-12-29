#pragma once

#include <cstddef>
#include <functional>

namespace Common {

// Adds one more value to the hash of several
template <typename T>
void hashCombine(size_t& hash, const T& value) {
  hash ^= std::hash<T>()(value) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
}

}
