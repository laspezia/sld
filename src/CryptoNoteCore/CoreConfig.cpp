// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "CoreConfig.h"

#include "Common/Util.h"
#include "Common/CommandLine.h"

namespace CryptoNote {

namespace {

const command_line::arg_descriptor<unsigned> argCheckThreads = {"check-threads",
  "Threads for the proofs of work of new blocks while the chain is being caught up, 0 is half of what the processor has", 0};

}

CoreConfig::CoreConfig() {
  configFolder = Tools::getDefaultDataDirectory();
}

void CoreConfig::init(const Common::ProgramOptions::variables_map& options) {
  if (options.count(command_line::arg_data_dir.name) != 0 && (!options[command_line::arg_data_dir.name].defaulted() || configFolder == Tools::getDefaultDataDirectory())) {
    configFolder = command_line::get_arg(options, command_line::arg_data_dir);
    configFolderDefaulted = options[command_line::arg_data_dir.name].defaulted();
  }
  checkThreads = command_line::get_arg(options, argCheckThreads);
}

void CoreConfig::initOptions(Common::ProgramOptions::options_description& desc) {
  command_line::add_arg(desc, argCheckThreads);
}
} //namespace CryptoNote
