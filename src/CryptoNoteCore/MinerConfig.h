// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#pragma once

#include <cstdint>
#include <string>

#include "Common/ProgramOptions.h"

namespace CryptoNote {

class MinerConfig {
public:
  MinerConfig();

  static void initOptions(Common::ProgramOptions::options_description& desc);
  void init(const Common::ProgramOptions::variables_map& options);

  std::string extraMessages;
  std::string startMining;
  uint32_t miningThreads;
};

} //namespace CryptoNote
