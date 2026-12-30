// The word lists and the way of writing a key in words are from Monero:
//
// Copyright (c) 2014-2018, The Monero Project
//
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without modification, are
// permitted provided that the following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice, this list of
//    conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright notice, this list
//    of conditions and the following disclaimer in the documentation and/or other
//    materials provided with the distribution.
//
// 3. Neither the name of the copyright holder nor the names of its contributors may be
//    used to endorse or promote products derived from this software without specific
//    prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
// EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
// THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
// PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
// STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
// THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#include "Phrase.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <vector>

#include "Common/StringTools.h"
#include "crypto/crypto.h"

namespace Phrase {

namespace {

constexpr uint32_t LIST_SIZE = 1626;
using List = std::array<std::string_view, LIST_SIZE>;

constexpr List ENGLISH = {
#include "WordsEnglish.inl"
};
constexpr List ENGLISH_OLD = {
#include "WordsEnglishOld.inl"
};

constexpr size_t KEY_WORDS = 24;
// So many letters tell the words of the present list from each other. The old list has no such rule.
constexpr size_t PREFIX = 3;

std::string_view shortened(std::string_view word) { return word.substr(0, PREFIX); }

// The word that repeats one of the others, chosen by all of them
size_t checkIndex(const std::vector<std::string>& words) {
  std::string joined;
  for (size_t i = 0; i < KEY_WORDS; ++i) {
    joined += shortened(words[i]);
  }
  return Common::crc32(joined) % KEY_WORDS;
}

std::optional<uint32_t> find(const List& list, std::string_view word, bool byPrefix) {
  auto place = std::find(list.begin(), list.end(), word);
  if (place == list.end() && byPrefix && word.size() >= PREFIX) {
    place = std::find_if(list.begin(), list.end(), [&](std::string_view known) { return shortened(known) == shortened(word); });
  }
  if (place == list.end()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(place - list.begin());
}

std::vector<std::string> split(std::string_view text) {
  std::vector<std::string> words(1);
  for (const char symbol : text) {
    const char small = symbol >= 'A' && symbol <= 'Z' ? static_cast<char>(symbol - 'A' + 'a') : symbol;
    if (small >= 'a' && small <= 'z') {
      words.back().push_back(small);
    } else if (!words.back().empty()) {
      words.emplace_back();
    }
  }
  if (words.back().empty()) {
    words.pop_back();
  }
  return words;
}

Crypto::SecretKey decode(const List& list, const std::vector<std::string>& words, bool byPrefix) {
  std::array<uint32_t, KEY_WORDS> numbers;
  for (size_t i = 0; i < KEY_WORDS; ++i) {
    const auto number = find(list, words[i], byPrefix);
    if (!number) {
      throw std::runtime_error("Word " + std::to_string(i + 1) + ", \"" + words[i] + "\", is not in the list. Look how it was written down");
    }
    numbers[i] = *number;
  }

  Crypto::SecretKey key{};
  static_assert(sizeof(key) == KEY_WORDS / 3 * sizeof(uint32_t));
  for (size_t i = 0; i < KEY_WORDS / 3; ++i) {
    const uint32_t first = numbers[i * 3];
    const uint32_t second = (LIST_SIZE - first + numbers[i * 3 + 1]) % LIST_SIZE;
    const uint32_t third = (LIST_SIZE - numbers[i * 3 + 1] + numbers[i * 3 + 2]) % LIST_SIZE;
    const uint64_t value = first + uint64_t(LIST_SIZE) * second + uint64_t(LIST_SIZE) * LIST_SIZE * third;
    // Three words can say a little more than four bytes can hold
    if (value > UINT32_MAX) {
      throw std::runtime_error("Words " + std::to_string(i * 3 + 1) + "-" + std::to_string(i * 3 + 3) + " cannot stand together: one of them is wrong");
    }
    const uint32_t part = static_cast<uint32_t>(value);
    std::memcpy(key.data + i * sizeof(part), &part, sizeof(part));
  }
  if (!Crypto::check_skey(key) || key == Crypto::SecretKey{}) {
    throw std::runtime_error("These words do not make a key: one of them is wrong or stands in a wrong place");
  }
  return key;
}

size_t countKnown(const List& list, const std::vector<std::string>& words) {
  return std::count_if(words.begin(), words.end(), [&](const std::string& word) { return find(list, word, false).has_value(); });
}

}

std::string fromKey(const Crypto::SecretKey& key) {
  std::vector<std::string> words;
  for (size_t i = 0; i < KEY_WORDS / 3; ++i) {
    uint32_t part;
    std::memcpy(&part, key.data + i * sizeof(part), sizeof(part));
    const uint32_t first = part % LIST_SIZE;
    const uint32_t second = (part / LIST_SIZE + first) % LIST_SIZE;
    const uint32_t third = (part / LIST_SIZE / LIST_SIZE + second) % LIST_SIZE;
    for (const uint32_t number : {first, second, third}) {
      words.emplace_back(ENGLISH[number]);
    }
  }

  std::string result;
  for (const std::string& word : words) {
    result += word + ' ';
  }
  return result + words[checkIndex(words)];
}

Reading toKey(std::string_view text) {
  const std::vector<std::string> words = split(text);
  if (words.size() == KEY_WORDS + 1) {
    const Crypto::SecretKey key = decode(ENGLISH, words, true);
    if (shortened(words[checkIndex(words)]) != shortened(words.back())) {
      throw std::runtime_error("The last word does not fit the others: one of the 25 is wrong or stands in a wrong place");
    }
    return {key, false};
  }
  if (words.size() == KEY_WORDS) {
    if (countKnown(ENGLISH, words) > countKnown(ENGLISH_OLD, words)) {
      throw std::runtime_error("There are 24 words of a phrase of 25: one is missing");
    }
    return {decode(ENGLISH_OLD, words, false), true};
  }
  throw std::runtime_error("A phrase has 25 words, or 24 if the wallet was made by sldw before build 787. There are " + std::to_string(words.size()) + " here");
}

}
