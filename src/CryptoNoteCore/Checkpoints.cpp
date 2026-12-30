// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers

#include "Checkpoints.h"

#include <charconv>
#include <sstream>
#include <stdexcept>

#include "Common/StringTools.h"

using namespace Logging;

namespace CryptoNote {

namespace {

bool wholeNumber(const std::string& text, uint32_t& value) {
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  return error == std::errc() && end == text.data() + text.size();
}

}

Checkpoints::Checkpoints(ILogger& log) : logger(log, "checkpoints") {}

bool Checkpoints::add_checkpoint(uint32_t height, const std::string& hash) {
  Crypto::Hash value = NULL_HASH;
  if (!Common::podFromHex(hash, value) || !m_points.emplace(height, value).second) {
    logger(ERROR, RED) << "WRONG HASH IN CHECKPOINTS!!!";
    return false;
  }
  return true;
}

size_t Checkpoints::read(std::istream& file) {
  size_t added = 0;
  size_t number = 0;
  for (std::string line; std::getline(file, line);) {
    ++number;
    std::istringstream words(line.substr(0, line.find('#')));
    std::string height;
    std::string hash;
    std::string rest;
    if (!(words >> height)) {
      continue;
    }
    uint32_t at = 0;
    Crypto::Hash value = NULL_HASH;
    if (!(words >> hash) || words >> rest || !wholeNumber(height, at) || at == 0 || !Common::podFromHex(hash, value)) {
      throw std::runtime_error("line " + std::to_string(number) + " is not a height and a hash");
    }
    const auto [place, isNew] = m_points.emplace(at, value);
    if (!isNew && place->second != value) {
      throw std::runtime_error("line " + std::to_string(number) + ": another block is known at the height " + height);
    }
    added += isNew;
  }
  return added;
}

bool Checkpoints::is_in_checkpoint_zone(uint32_t height) const {
  return !m_points.empty() && height <= m_points.rbegin()->first;
}

bool Checkpoints::check_block(uint32_t height, const Crypto::Hash& hash, bool& isCheckpoint) const {
  const auto place = m_points.find(height);
  isCheckpoint = place != m_points.end();
  if (!isCheckpoint) {
    return true;
  }
  if (place->second != hash) {
    logger(ERROR, RED) << "CHECKPOINT FAILED FOR HEIGHT " << height << ". EXPECTED HASH: " << place->second << ", FETCHED HASH: " << hash;
    return false;
  }
  logger(INFO, CYAN) << "CHECKPOINT PASSED FOR HEIGHT " << height << " " << hash;
  return true;
}

bool Checkpoints::check_block(uint32_t height, const Crypto::Hash& hash) const {
  bool ignored = false;
  return check_block(height, hash, ignored);
}

bool Checkpoints::is_alternative_block_allowed(uint32_t blockCount, uint32_t height, uint32_t deepest) const {
  if (height == 0) {
    return false;
  }
  // Addition, not subtraction: on a chain shorter than the window the difference wrapped around and refused every block.
  if (uint64_t(height) + deepest < blockCount) {
    logger(ERROR, RED) << "Too late, dude, the train left " << blockCount - height << " blocks ago, rejected...";
    return false;
  }
  // Not below the last checkpoint our chain has passed. The first block has the height 0
  const auto next = m_points.upper_bound(blockCount == 0 ? 0 : blockCount - 1);
  return next == m_points.begin() || std::prev(next)->first < height;
}

}
