// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers

#pragma once

#include <string>
#include <stdexcept>
#include <cstdint>

#include "Common/ProgramOptions.h"

namespace PaymentService {

class ConfigurationError : public std::runtime_error {
public:
  ConfigurationError(const char* desc) : std::runtime_error(desc) {}
};

struct Configuration {
  Configuration();

  void init(const Common::ProgramOptions::variables_map& options);
  static void initOptions(Common::ProgramOptions::options_description& desc);

  std::string bindAddress;
  uint16_t bindPort;
  std::string rpcUser;
  std::string rpcPassword;

  std::string containerFile;
  std::string containerPassword;
  std::string logFile;
  std::string serverRoot;

  bool generateNewContainer;
  bool daemonize;
  bool registerService;
  bool unregisterService;
  bool testnet;
  bool printAddresses;

  size_t logLevel;
};

} //namespace PaymentService
