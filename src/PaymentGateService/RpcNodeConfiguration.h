// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#pragma once

#include <cstdint>
#include "Common/ProgramOptions.h"

namespace PaymentService {

class RpcNodeConfiguration {
public:
  RpcNodeConfiguration();

  static void initOptions(Common::ProgramOptions::options_description& desc);
  void init(const Common::ProgramOptions::variables_map& options);

  std::string daemonHost;
  uint16_t daemonPort;
};

} //namespace PaymentService
