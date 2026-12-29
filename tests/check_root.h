// A block of ours inside a block of another coin whose payment to the miner has confidential amounts, RingCT. We never make such ones, but they
// are read before any other check, so anybody can send them.
#pragma once

#include <cstdint>
#include <string>

namespace check {

inline std::string number(uint64_t value) {
  std::string out;
  for (; value >= 0x80; value >>= 7) {
    out.push_back(static_cast<char>(value | 0x80));
  }
  out.push_back(static_cast<char>(value));
  return out;
}

struct Root {
  enum Kind : uint8_t { NOTHING, FULL, SIMPLE };

  Kind kind = NOTHING;
  size_t inputs = 1;
  size_t outputs = 1;
  size_t signatures = 1;  // so many are really there
  size_t rangeProofs = SIZE_MAX;  // the same, as many as outputs if nothing is said
  size_t ring = 0;  // of an input that spends something, 0 is an input that makes new coins

  std::string block() const {
    const auto zeros = [](size_t count) { return std::string(count, '\0'); };
    std::string out = number(4) + number(0) + zeros(32);  // our header
    out += number(1) + number(0) + number(1) + zeros(32) + zeros(4) + number(1);  // the outer block has one payment
    out += number(2) + number(0);  // of the second version
    out += number(inputs);
    for (size_t i = 0; i < inputs; ++i) {
      out += ring == 0 ? '\xFF' + number(1) : '\x02' + number(1) + number(ring) + std::string(ring, '\x01') + zeros(32);
    }
    out += number(outputs);
    for (size_t i = 0; i < outputs; ++i) {
      out += number(1) + '\x02' + zeros(32);
    }
    out += number(35) + '\x03' + number(33) + number(0) + zeros(32);  // our mark
    if (inputs != 0) {
      out += static_cast<char>(kind);
      if (kind != NOTHING) {
        out += number(0) + zeros((kind == SIMPLE ? inputs * 32 : 0) + outputs * (64 + 32));
        out += zeros((rangeProofs == SIZE_MAX ? outputs : rangeProofs) * 6176);
        out += zeros(signatures * ((ring == 0 ? 1 : ring) * (kind == SIMPLE ? 2 : inputs + 1) * 32 + 32));
      }
    }
    out += number(1) + number(0) + number(1) + '\xFF' + number(1) + number(0) + number(0);  // the payment to our miner
    return out + number(0);  // and no others
  }
};

}  // namespace check
