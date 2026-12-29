// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//
// Blocks that are known to be right. The chain up to the last of them is taken by the hash alone, and nobody can replace it.
#pragma once

#include <istream>
#include <map>
#include <string>

#include "CryptoNoteBasicImpl.h"
#include "CryptoNoteConfig.h"
#include "Logging/LoggerRef.h"

namespace CryptoNote {

class Checkpoints {
public:
  explicit Checkpoints(Logging::ILogger& log);

  bool add_checkpoint(uint32_t height, const std::string& hash);
  // A line for each: height and hash, # begins a remark. Throws if a line is wrong or does not agree with what is known already.
  // Returns how many have been added.
  size_t read(std::istream& file);
  const std::map<uint32_t, Crypto::Hash>& points() const { return m_points; }

  bool is_in_checkpoint_zone(uint32_t height) const;
  bool check_block(uint32_t height, const Crypto::Hash& hash) const;
  bool check_block(uint32_t height, const Crypto::Hash& hash, bool& isCheckpoint) const;
  // deepest - how many last blocks may be replaced
  bool is_alternative_block_allowed(uint32_t blockCount, uint32_t height, uint32_t deepest) const;

private:
  std::map<uint32_t, Crypto::Hash> m_points;
  mutable Logging::LoggerRef logger;
};

}
