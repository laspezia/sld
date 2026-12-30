#pragma once

#include <string>
#include <string_view>

#include "CryptoTypes.h"

// The secret spend key written in words. It is the whole wallet: the view key is made from it.
namespace Phrase {

// 24 words of the key and one more that shows a mistake in them
std::string fromKey(const Crypto::SecretKey& key);

struct Reading {
  Crypto::SecretKey key;
  // 24 words of the old list, as sldw gave before build 787: there is nothing in them to notice a wrong word by
  bool isOld;
};

// Numbers, commas, capital letters and extra spaces do not matter. What is wrong is said in the exception, for a person to read.
Reading toKey(std::string_view text);

}
