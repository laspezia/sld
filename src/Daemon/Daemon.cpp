// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
//----------------------------------------------------------------------------------------------------------------------
#include "Daemon.h"

#include "rulez.h"
#include "version.h"

#include "Common/CommandLine.h"
#include "Common/ProgramOptions.h"

#include "CryptoNoteConfig.h"

#include "DaemonCommandsHandler.h"

#include "Common/SignalHandler.h"
#include "Common/PathTools.h"
#include "Common/Util.h"
#include "crypto/hash.h"
#include "CryptoNoteCore/Core.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/Currency.h"
#include "CryptoNoteCore/Miner.h"
#include "CryptoNoteCore/MinerConfig.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolHandler.h"
#include "P2p/NetNode.h"
#include "P2p/NetNodeConfig.h"
#include "Rpc/RpcServer.h"
#include "Rpc/RpcServerConfig.h"

#include "System/IpAddress.h"

#include <Logging/LoggerManager.h>

#include "zrainbow.h"

#include <filesystem>
#include <fstream>
#include <mutex>

#if defined(WIN32)
#include <crtdbg.h>
#endif
//----------------------------------------------------------------------------------------------------------------------
using Common::JsonValue;
using namespace CryptoNote;
using namespace Logging;

namespace po = Common::ProgramOptions;

namespace
{
  const command_line::arg_descriptor<std::string> arg_config_file = {"config-file", "Settings file, for example when one program works as several nodes. By default sldd.conf next to the program, then sld.ini in the data directory", ""};
  const command_line::arg_descriptor<std::string> arg_checkpoints = {"checkpoints", "File with checkpoints that came after this program. By default checkpoints.txt next to the program", ""};
  const command_line::arg_descriptor<uint32_t>    arg_rollback    = {"rollback", "Take so many last blocks off the chain, they will come from the network again", 0};
  const command_line::arg_descriptor<bool>        arg_os_version  = {"os-version", ""};
  const command_line::arg_descriptor<std::string> arg_log_file    = {"log-file", "By default the name of the program or of the file from --config-file with .log, next to it", ""};
  const command_line::arg_descriptor<int>         arg_log_level   = {"log-level", "0 - errors only, 1 - warnings, 2 - what is going on, 3 - details, 4 - everything", 2}; // info level
  const command_line::arg_descriptor<bool>        arg_console     = {"no-console", "Disable daemon console commands"};
  const command_line::arg_descriptor<std::string> arg_service_name = {"service-name", "Name of the Windows service, only slddsvc looks at it. Several nodes as services need different ones", "slddsvc"};
  const command_line::arg_descriptor<bool>        arg_no_firewall_rule = {"no-firewall-rule", "Do not open the ports of the node in the Windows firewall", false};
  const command_line::arg_descriptor<bool>        arg_below_minimum = {"below-minimum", "Mine without other nodes too, and do not throw away the last blocks when there are "
    "no other nodes and the network has less than 1 KH/s, or 4 KH/s after the fork. For the one who starts a network or keeps the last node of it", false};
  const command_line::arg_descriptor<bool>        arg_testnet_on  = {"testnet", "Used to deploy test nets. Checkpoints and hardcoded seeds are ignored, "
    "network id is changed. Use it with --data-dir flag. The wallet must be launched with --testnet flag.", false};
}
//----------------------------------------------------------------------------------------------------------------------
bool command_line_preprocessor(const Common::ProgramOptions::variables_map& vm, LoggerRef& logger);

//----------------------------------------------------------------------------------------------------------------------
JsonValue buildLoggerConfiguration(Level level, const std::string& logfile, bool hasConsole) {
  JsonValue loggerConfiguration(JsonValue::OBJECT);
  loggerConfiguration.insert("globalLevel", static_cast<int64_t>(level));

  JsonValue& cfgLoggers = loggerConfiguration.insert("loggers", JsonValue::ARRAY);

  JsonValue& fileLogger = cfgLoggers.pushBack(JsonValue::OBJECT);
  fileLogger.insert("type", "file");
  fileLogger.insert("filename", logfile);
  fileLogger.insert("level", static_cast<int64_t>(TRACE));
  if (!hasConsole) {
    return loggerConfiguration;
  }

  JsonValue& consoleLogger = cfgLoggers.pushBack(JsonValue::OBJECT);
  consoleLogger.insert("type", "console");
  consoleLogger.insert("level", static_cast<int64_t>(TRACE));
  consoleLogger.insert("pattern", "%T %L ");

  return loggerConfiguration;
}
//----------------------------------------------------------------------------------------------------------------------
// The settings are the same as in the command line, and the command line wins. Everything is commented out: the file made
// by the program changes nothing until somebody edits it.
const char SETTINGS_TEMPLATE[] = R"(# Settings of the Soldo daemon. Remove the # to change something, restart the daemon after that.
# The same names work in the command line with two dashes in front, and there they are stronger. Only the lists of nodes add up.

# Several nodes on one computer: each needs a chain and two ports of its own, that is data-dir, p2p-bind-port and rpc-bind-port. Put each
# into a folder of its own with a file like this one, or start them so: sldd --config-file D:\Soldo\two.conf
# All of it is told at https://github.com/laspezia/DOC

# Where the chain is. The whole path: a short one is counted from the folder the program is started in
#data-dir = D:\Soldo

# The name of the Windows service, only slddsvc looks at it. Several nodes as services need different names
#service-name = slddsvc2

# Nodes to stay connected to: address or name with the port, [address]:port for IPv6. A line for each, two in one line are an error. They go
# into the list of known nodes at once
#add-peer = node.example:33711
#add-peer = 192.0.2.1:33711
#add-peer = [2001:db8::1]:33711

# The same, but these get into the list of known nodes only when they have answered
#add-priority-node = node.example:33711

# Connect only to these nodes: those above, seed-node and the known ones are not used then. Whoever connects to this node is let in all the same
#add-exclusive-node = node.example:33711

# Where a new node learns about the others
#seed-node = node.example:33711

# Checkpoints that came after this program, checkpoints.txt next to it if nothing is said
#checkpoints = D:\Soldo\checkpoints.txt

# Port for other nodes, and the address to listen at (all of them if it is not set)
#p2p-bind-port = 33711
#p2p-bind-ip = 192.0.2.1
# The port that is open on the router, if it is another one
#p2p-external-port = 33711
# Do not ask the router to open the port
#no-upnp = true
# Do not open the port in the Windows firewall, and the port for wallets if rpc-bind-ip lets other computers in
#no-firewall-rule = true
# Do not tell the others how to reach this node
#hide-my-port = true
# Take addresses of home networks from any node. Without it only a node of the same network is believed
#allow-local-ip = true

# Port for wallets. Only the programs on this computer can reach it while the address is 127.0.0.1
#rpc-bind-port = 33712
#rpc-bind-ip = 127.0.0.1
# A node open to other people's wallets: the commands that change something are refused
#public = true
# Site whose pages may use this node from a browser, * for any
#rpc-allow-origin = https://explorer.example
# Ask for a name and a password. A wallet sends them: sldw --daemon-address name:password@host:port
#rpc-user = name
#rpc-password = password

# 0 - errors only, 1 - warnings, 2 - what is going on, 3 - details, 4 - everything
#log-level = 2
#log-file = sldd.log
# Work without the console, for a service
#no-console = true

# Without other nodes this one does not mine: nobody would take the blocks. If it has been alone for five minutes and the network has less
# than 1 KH/s (4 KH/s after the fork), the last 100 blocks are thrown away as a branch of its own, and it starts anew. This forbids both
#below-minimum = true

# Mine to this address
#start-mining = L...
#mining-threads = 1
# Texts for the blocks you mine: a file with a line for each, in base64
#extra-messages-file = D:\Soldo\texts.txt

# Threads to check new blocks with while the node is catching up, 0 - a half of the processor
#check-threads = 0

# A network of its own for tests, with a data-dir of its own. The wallet needs --testnet too
#testnet = true
)";
//----------------------------------------------------------------------------------------------------------------------
std::filesystem::path findSettings(const std::filesystem::path& programFolder, const std::filesystem::path& dataFolder) {
  const std::filesystem::path own = programFolder / (std::string(CRYPTONOTE_TICKER) + "d.conf");
  const std::filesystem::path old = dataFolder / (std::string(CRYPTONOTE_TICKER) + ".ini");
  std::error_code ignore;
  if (std::filesystem::exists(own, ignore)) {
    return own;
  }
  if (std::filesystem::exists(old, ignore)) {
    return old;
  }
  // Not a trouble if it cannot be written: a program folder is often closed.
  std::ofstream(own) << SETTINGS_TEMPLATE;
  return {};
}
//----------------------------------------------------------------------------------------------------------------------
// A wrong file stops the daemon: the one who has put it there thinks that the node is protected.
void readCheckpoints(const std::string& name, bool isWanted, Checkpoints& checkpoints, LoggerRef& logger) {
  std::ifstream file(name);
  if (!file) {
    if (isWanted) {
      throw std::runtime_error("no file with checkpoints " + name);
    }
    return;
  }
  try {
    const size_t added = checkpoints.read(file);
    logger(INFO) << "Checkpoints from " << name << ": " << added << " new, the last one is " << (checkpoints.points().empty() ? 0 : checkpoints.points().rbegin()->first);
  } catch (const std::exception& e) {
    throw std::runtime_error(name + ", " + e.what());
  }
}
//----------------------------------------------------------------------------------------------------------------------
// From the command line and the settings file. False: there is nothing to do, everything has been said
bool readOptions(int argc, char* argv[], po::variables_map& vm, std::string& settingsFile) {
  po::options_description desc_cmd_only("Command line options");
  po::options_description desc_cmd_sett("Command line options and settings options");

  command_line::add_arg(desc_cmd_only, command_line::arg_help);
  command_line::add_arg(desc_cmd_only, command_line::arg_version);
  command_line::add_arg(desc_cmd_only, arg_os_version);
  // tools::get_default_data_dir() can't be called during static initialization
  command_line::add_arg(desc_cmd_sett, command_line::arg_data_dir, Tools::getDefaultDataDirectory());
  command_line::add_arg(desc_cmd_only, arg_config_file);
  command_line::add_arg(desc_cmd_only, arg_rollback);

  command_line::add_arg(desc_cmd_sett, arg_checkpoints);
  command_line::add_arg(desc_cmd_sett, arg_log_file);
  command_line::add_arg(desc_cmd_sett, arg_log_level);
  command_line::add_arg(desc_cmd_sett, arg_console);
  command_line::add_arg(desc_cmd_sett, arg_service_name);
  command_line::add_arg(desc_cmd_sett, arg_testnet_on);
  command_line::add_arg(desc_cmd_sett, arg_below_minimum);
  command_line::add_arg(desc_cmd_sett, arg_no_firewall_rule);

  RpcServerConfig::initOptions(desc_cmd_sett);
  CoreConfig::initOptions(desc_cmd_sett);
  NetNodeConfig::initOptions(desc_cmd_sett);
  MinerConfig::initOptions(desc_cmd_sett);

  po::options_description desc_options("Allowed options");
  desc_options.add(desc_cmd_only).add(desc_cmd_sett);
  // "--se" in an old script goes on being seed-node
  desc_options.onlyInFull({arg_service_name.name});

  return command_line::handle_error_helper(desc_options, [&]()
  {
    // Without the list of positional options a word that belongs to nothing would be dropped silently.
    po::store(po::command_line_parser(argc, argv).options(desc_options).positional({}).run(), vm);

    if (command_line::get_arg(vm, command_line::arg_help))
    {
      std::cout << CryptoNote::CRYPTONOTE_NAME << " " << PROJECT_VERSION_LONG << ENDL << ENDL;
      std::cout << desc_options << std::endl;
      	
      return false;
    }

    std::filesystem::path config = command_line::get_arg(vm, arg_config_file);
    if (config.empty()) {
      config = findSettings(std::filesystem::path(argv[0]).parent_path(), command_line::get_arg(vm, command_line::arg_data_dir));
    } else if (!std::filesystem::exists(config)) {
      if (std::ofstream file(config); file << SETTINGS_TEMPLATE) {
        throw std::runtime_error("There was no settings file " + config.string() + ". It has been made now, nothing is set in it yet. A second node on this "
          "computer needs its own data-dir, p2p-bind-port and rpc-bind-port: write them there and start again");
      }
      throw std::runtime_error("no settings file " + config.string());
    }

    if (!config.empty()) {
      std::ifstream file(config);
      po::store(po::parse_config_file(file, desc_cmd_sett), vm);
      settingsFile = config.string();
    }
    po::notify(vm);
    return true;
  });
}
//----------------------------------------------------------------------------------------------------------------------
std::string findLogFile(const po::variables_map& vm, const char* program, bool isService) {
  const std::string module = Common::NativePathToGeneric(program);
  // A service may write only where the chain is
  const std::string folder = isService ? Common::NativePathToGeneric(command_line::get_arg(vm, command_line::arg_data_dir)) : Common::GetPathDirectory(module);
  const std::string named = Common::NativePathToGeneric(command_line::get_arg(vm, arg_log_file));
  if (named.empty()) {
    // One program and several files are several nodes, and each has a log of its own
    const std::string config = Common::NativePathToGeneric(command_line::get_arg(vm, arg_config_file));
    if (!isService && !config.empty()) {
      return Common::ReplaceExtenstion(config, ".log");
    }
    return isService ? Common::CombinePath(folder, Common::ReplaceExtenstion(std::filesystem::path(program).filename().string(), ".log")) : Common::ReplaceExtenstion(module, ".log");
  }
  return Common::HasParentPath(named) ? named : Common::CombinePath(folder, named);
}
//----------------------------------------------------------------------------------------------------------------------
// The ports that other computers come to
std::vector<WindowsFirewall::Port> portsForOthers(const po::variables_map& vm, const NetNodeConfig& net, const RpcServerConfig& rpc) {
  if (command_line::get_arg(vm, arg_no_firewall_rule)) {
    return {};
  }
  const auto isForOthers = [](const std::string& bindIp) {
    const auto address = System::IpAddress::parse(bindIp);
    return !address || !address->isLoopback();
  };
  std::vector<WindowsFirewall::Port> ports;
  if (isForOthers(net.getBindIp())) {
    ports.push_back({net.getBindPort(), false});
  }
  if (isForOthers(rpc.bindIp)) {
    ports.push_back({rpc.bindPort, true});
  }
  return ports;
}
//----------------------------------------------------------------------------------------------------------------------
DaemonPlaces findDaemonPlaces(int argc, char* argv[]) {
  po::variables_map vm;
  std::string settingsFile;
  if (!readOptions(argc, argv, vm, settingsFile)) {
    throw std::runtime_error("the options are wrong");
  }
  DaemonPlaces places{command_line::get_arg(vm, command_line::arg_data_dir), !vm[command_line::arg_data_dir.name].defaulted(), findLogFile(vm, argv[0], true),
    command_line::get_arg(vm, arg_service_name), {}, {}};
  NetNodeConfig net;
  if (!net.init(vm)) {
    throw std::runtime_error(net.getError());
  }
  RpcServerConfig rpc;
  rpc.init(vm);
  places.ports = portsForOthers(vm, net, rpc);
  const std::filesystem::path program = std::filesystem::path(argv[0]).parent_path();
  const std::string checkpoints = command_line::get_arg(vm, arg_checkpoints);
  for (const std::filesystem::path& file : {settingsFile.empty() ? program / (std::string(CRYPTONOTE_TICKER) + "d.conf") : std::filesystem::path(settingsFile),
         checkpoints.empty() ? program / "checkpoints.txt" : std::filesystem::path(checkpoints)}) {
    if (std::filesystem::exists(file)) {
      places.files.push_back(std::filesystem::absolute(file).string());
    }
  }
  return places;
}
//----------------------------------------------------------------------------------------------------------------------
// Whoever wants to stop the node does it through this: the node may be starting anew just then, and there is nothing to stop.
struct StopSwitch {
  void use() {
    const std::lock_guard lock(mutex);
    isUsed = true;
    if (stop) {
      stop();
    }
  }
  void connect(std::function<void()> how) {
    const std::lock_guard lock(mutex);
    stop = std::move(how);
    if (isUsed && stop) {
      stop();
    }
  }
  bool wasUsed() {
    const std::lock_guard lock(mutex);
    return isUsed;
  }

  std::mutex mutex;
  std::function<void()> stop;
  bool isUsed = false;
};
// What goes from one run to the next
struct NextRun {
  bool isWanted = false;
  bool isFirst = true;
  std::string miningAddress;
  uint32_t miningThreads = 0;
};
//----------------------------------------------------------------------------------------------------------------------
int runOnce(int argc, char* argv[], const DaemonHost& host, StopSwitch& stopSwitch, NextRun& nextRun)
{
#ifdef WIN32
	_CrtSetDbgFlag ( _CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF );
#endif

  LoggerManager logManager;
  LoggerRef logger(logManager, "daemon");

  try {
    po::variables_map vm;
    std::string settingsFile;
    if (!readOptions(argc, argv, vm, settingsFile)) {
      return 1;
    }
  
    const std::string cfgLogFile = findLogFile(vm, argv[0], host.isService);
    if (host.isService) {
      Tools::create_directories_if_necessary(command_line::get_arg(vm, command_line::arg_data_dir));
    }

    Level cfgLogLevel = static_cast<Level>(static_cast<int>(Logging::ERROR) + command_line::get_arg(vm, arg_log_level));

    // configure logging
    logManager.configure(buildLoggerConfiguration(cfgLogLevel, cfgLogFile, !host.isService));

    logger(INFO,CYAN) << CryptoNote::CRYPTONOTE_NAME << " daemon " << PROJECT_VERSION_LONG;

    if (command_line_preprocessor(vm, logger)) {
      return 0;
	  }

    logger(INFO) << "Module folder: " << argv[0];
    if (!settingsFile.empty()) {
      logger(INFO) << "Settings: " << settingsFile;
    }

    bool testnet_mode = command_line::get_arg(vm, arg_testnet_on);
    if (testnet_mode) {
      logger(INFO,BRIGHT_MAGENTA) << "Starting in testnet mode!";
    }

    //create objects and link them
    CryptoNote::CurrencyBuilder currencyBuilder(logManager);
    currencyBuilder.testnet(testnet_mode);

    try {
      currencyBuilder.currency();
    } catch (std::exception&) {
      std::cout << "GENESIS_COINBASE_TX_HEX in CryptoNoteConfig.h is wrong. The program " << CryptoNote::CRYPTONOTE_TICKER << "g makes a new one." << std::endl;
      return 1;
    }

    CryptoNote::Currency currency = currencyBuilder.currency();
    CryptoNote::core ccore(currency, nullptr, logManager);

    CryptoNote::Checkpoints checkpoints(logManager);
    if (!testnet_mode) {
      for (const auto& cp : CryptoNote::CHECKPOINTS) {
        checkpoints.add_checkpoint(cp.height, cp.blockId);
      }
    }
    std::string checkpointsFile = command_line::get_arg(vm, arg_checkpoints);
    const bool isCheckpointsFileNamed = !checkpointsFile.empty();
    if (!isCheckpointsFileNamed) {
      checkpointsFile = (std::filesystem::path(argv[0]).parent_path() / "checkpoints.txt").string();
    }
    // The file next to the program is of the real chain
    if (isCheckpointsFileNamed || !testnet_mode) {
      readCheckpoints(checkpointsFile, isCheckpointsFileNamed, checkpoints, logger);
    }
    ccore.set_checkpoints(std::move(checkpoints));

    CoreConfig coreConfig;
    coreConfig.init(vm);
    NetNodeConfig netNodeConfig;
    if (!netNodeConfig.init(vm)) {
      logger(ERROR, BRIGHT_RED) << netNodeConfig.getError();
      return 1;
    }
    netNodeConfig.setTestnet(testnet_mode);
    MinerConfig minerConfig;
    minerConfig.init(vm);
    if (!nextRun.miningAddress.empty()) {
      minerConfig.startMining = nextRun.miningAddress;
      minerConfig.miningThreads = nextRun.miningThreads;
    }
    RpcServerConfig rpcConfig;
    rpcConfig.init(vm);

    if (!Tools::directoryExists(coreConfig.configFolder)) {
      logger(INFO) << "A new data folder: " << coreConfig.configFolder;
    }
    if (!Tools::create_directories_if_necessary(coreConfig.configFolder)) {
      throw std::runtime_error("Can't create directory: " + coreConfig.configFolder);
    }

#ifdef _WIN32
    // Before anything listens, or Windows would open a window of its own
    if (nextRun.isFirst) {
      const auto firewall = WindowsFirewall::open(portsForOthers(vm, netNodeConfig, rpcConfig));
      if (!firewall.text.empty()) {
        logger(firewall.isOpen ? INFO : WARNING, firewall.isOpen ? DEFAULT : BRIGHT_YELLOW) << firewall.text;
      }
    }
#endif

    System::Dispatcher dispatcher;

    CryptoNote::CryptoNoteProtocolHandler cprotocol(currency, dispatcher, ccore, nullptr, logManager);
    CryptoNote::NodeServer p2psrv(dispatcher, cprotocol, logManager);
    CryptoNote::RpcServer rpcServer(dispatcher, logManager, ccore, p2psrv, cprotocol);

    cprotocol.set_p2p_endpoint(&p2psrv);
    ccore.set_cryptonote_protocol(&cprotocol);
    DaemonCommandsHandler dch(ccore, p2psrv, logManager, checkpointsFile);

    // initialize objects
    logger(INFO) << "Initializing p2p server...";
    if (!p2psrv.init(netNodeConfig)) {
      logger(ERROR, BRIGHT_RED) << "Failed to initialize p2p server.";
      return 1;
    }
    logger(INFO) << "P2p server initialized OK";

    //logger(INFO) << "Initializing core rpc server...";
    //if (!rpc_server.init(vm)) {
    //  logger(ERROR, BRIGHT_RED) << "Failed to initialize core rpc server.";
    //  return 1;
    //}
    // logger(INFO, BRIGHT_GREEN) << "Core rpc server initialized OK on port: " << rpc_server.get_binded_port();

    // initialize core here
    logger(INFO) << "Initializing core...";
    if (!ccore.init(coreConfig, minerConfig, true)) {
      logger(ERROR, BRIGHT_RED) << "Failed to initialize core";
      return 1;
    }
    logger(INFO) << "Core initialized OK";
    if (const uint32_t blocks = nextRun.isFirst ? command_line::get_arg(vm, arg_rollback) : 0) {
      ccore.rollback(blocks);
    }

    // start components
    if (!host.isService && !command_line::has_arg(vm, arg_console)) {
      dch.start_handling();
    }

    logger(INFO) << "Starting core rpc server on address " << rpcConfig.getBindAddress();
    rpcServer.setAllowedOrigin(rpcConfig.allowedOrigin);
    rpcServer.start(rpcConfig.bindIp, rpcConfig.bindPort, rpcConfig.user, rpcConfig.password);
	rpcServer.set_public_node(rpcConfig.is_public_node);
    logger(INFO) << "Core rpc server started ok";

    uint32_t dropped = 0;
    if (!testnet_mode && !command_line::get_arg(vm, arg_below_minimum)) {
      LoneNodeRules rules;
      rules.folder = coreConfig.configFolder;
      rules.droppable = [&ccore] { return ccore.blocksAboveCheckpoints(); };
      rules.leave = [&](uint32_t count) {
        logger(WARNING, BRIGHT_YELLOW) << "No other nodes for " << parameters::LONE_NODE_PATIENCE / 60 << " minutes, and the network has less than "
          << currency.leastHashrateAt(ccore.get_current_blockchain_height()) << " hashes a second. This looks like a branch of our own: the last " << count
          << " blocks are thrown away, and the node starts anew. --below-minimum forbids this";
        dropped = count;
        p2psrv.sendStopSignal();
      };
      cprotocol.watchLoneliness(std::move(rules));
    } else {
      cprotocol.allowAlone();
    }

    struct Disconnect {
      StopSwitch& from;
      ~Disconnect() { from.connect(nullptr); }
    } disconnect{stopSwitch};
    stopSwitch.connect([&dch, &p2psrv] {
      p2psrv.sendStopSignal();
      dch.stop_handling();
    });
    if (nextRun.isFirst) {
      if (!host.isService) {
        Tools::SignalHandler::install([&stopSwitch] { stopSwitch.use(); });
      }
      host.onRunning([&stopSwitch] { stopSwitch.use(); });
    }

    logger(INFO) << "Starting p2p net loop...";
    p2psrv.run();
    logger(INFO) << "p2p net loop stopped";


    //stop components
    logger(INFO) << "Stopping core rpc server...";
    rpcServer.stop();

    nextRun = NextRun();
    if (dropped != 0 && !stopSwitch.wasUsed()) {
      nextRun.isWanted = true;
      if (const auto task = ccore.get_miner().task()) {
        nextRun.miningAddress = currency.accountAddressAsString(task->first);
        nextRun.miningThreads = task->second;
      }
      ccore.rollback(dropped);
    }

    logger(INFO) << "Deinitializing core...";
    ccore.deinit();
    ccore.set_cryptonote_protocol(NULL);

    logger(INFO) << "Deinitializing p2p...";
    p2psrv.deinit();
    cprotocol.set_p2p_endpoint(NULL);

    dch.stop_handling();
	
  } catch (const std::exception& e) {
    logger(ERROR, BRIGHT_RED) << "Exception: " << e.what();
    return 1;
  }

  logger(INFO) << (nextRun.isWanted ? "Starting anew." : "Node stopped.");
  return 0;
}
//----------------------------------------------------------------------------------------------------------------------
int runDaemon(int argc, char* argv[], const DaemonHost& host) {
  // The handler of Ctrl+C may be called even after this function
  static StopSwitch stopSwitch;
  NextRun nextRun;
  for (;;) {
    const int code = runOnce(argc, argv, host, stopSwitch, nextRun);
    if (code != 0 || !nextRun.isWanted || stopSwitch.wasUsed()) {
      return code;
    }
    nextRun.isWanted = false;
    nextRun.isFirst = false;
    std::cin.clear();
  }
}

bool command_line_preprocessor(const Common::ProgramOptions::variables_map &vm, LoggerRef &logger) {
  bool exit = false;

  if (command_line::get_arg(vm, command_line::arg_version)) {
    std::cout << CryptoNote::CRYPTONOTE_NAME << " " << PROJECT_VERSION_LONG << ENDL;
    exit = true;
  }
  if (command_line::get_arg(vm, arg_os_version)) {
    std::cout << "OS: " << Tools::get_os_version_string() << ENDL;
    exit = true;
  }

  if (exit) {
    return true;
  }

  return false;
}
