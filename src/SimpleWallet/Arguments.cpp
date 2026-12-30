#include "Arguments.h"

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

#include "Common/CommandLine.h"
#include "Common/PathTools.h"
#include "Common/ProgramOptions.h"
#include "Common/StringTools.h"
#include "CryptoNoteConfig.h"
#include "Logging/ILogger.h"
#include "Rpc/HttpClient.h"
#include "WalletConsole.h"
#include "WindowsService/WindowsService.h"
#include "version.h"
#undef ERROR

namespace po = Common::ProgramOptions;

namespace {

using Text = command_line::arg_descriptor<std::string>;
using Flag = command_line::arg_descriptor<bool>;
using Number = command_line::arg_descriptor<uint32_t>;
using Port = command_line::arg_descriptor<uint16_t>;

const Text WALLET_FILE = {"wallet-file", "Open the wallet <arg>", ""};
const Text GENERATE = {"generate-new-wallet", "Make a new wallet and save it to <arg>. With one of the three --restore or with --view-only it is not new", ""};
const Text PASSWORD = {"password", "The password of the wallet. Other programs see what is in the command line, better type it when asked", "", true};
const Flag RESTORE_SEED = {"restore-seed", "Bring a wallet back by its seed: 25 words, or 24 from sldw before build 787", false};
const Flag RESTORE_KEYS = {"restore-keys", "Bring a wallet back by its two private keys", false};
const Flag RESTORE_LEGACY = {"restore-legacy", "Bring a wallet back by the long private key of the old window wallet", false};
const Flag VIEW_ONLY = {"view-only", "Make a wallet that only sees what comes in, by the address and the private view key", false};
const Text SEED = {"seed", "The words for --restore-seed, in quotes", ""};
const Text SPEND_KEY = {"spend-key", "The private spend key for --restore-keys", ""};
const Text VIEW_KEY = {"view-key", "The private view key for --restore-keys or --view-only", ""};
const Text LEGACY_KEY = {"legacy-key", "The key for --restore-legacy", ""};
const Text ADDRESS = {"address", "The address for --view-only", ""};
const Number WALLET_NUMBER = {"wallet-number", "Which wallet of the seed to make with --restore-seed: 0 is the first one, 1, 2 and so on are others, nobody sees that they belong to one person", 0};
const Number ADDRESSES = {"addresses", "How many addresses the restored wallet had, see the command \"address\"", 1};
const Flag SAVE_KEYS_BACKUP = {"save-keys-backup", "Write the keys, the seed and the password of the new wallet into a text file next to it, not protected in any way", false};
const Text NODE_ADDRESS = {"daemon-address", "The node, [<name>:<password>@]<host>[:<port>]. This computer if it is left out", ""};
const Text NODE_HOST = {"daemon-host", "The host of the node", ""};
const Port NODE_PORT = {"daemon-port", "The port of the node", 0};
const Flag TESTNET = {"testnet", "For a test network, the node has to be started with --testnet too", false};
const Flag SILENT = {"silent", "Say nothing about new payments", false};
const Text LOG_FILE = {"log-file", "Where to write the log, sldw.log next to the program if it is left out", ""};
const Number LOG_LEVEL = {"log_level", "How much is written to the log, 0-4", Logging::INFO};
const command_line::arg_descriptor<std::vector<std::string>> COMMAND = {"command", "To do at once, as if it was typed"};
const Flag CLASSIC = {"classic", "Not needed any more, only for old scripts", false};
const Flag NOCACHE = {"nocache", "Not needed any more, only for old scripts", false};
const Port RPC_PORT = {"rpc-bind-port", "Serve programs by JSON-RPC on this port instead of talking to a person", 0};
const Text RPC_IP = {"rpc-bind-ip", "The address to serve on. The one who has the password controls the money, and the connection is not encrypted: do not open it to the internet", "127.0.0.1"};
const Text RPC_USER = {"rpc-user", "The name a program has to give", ""};
const Text RPC_PASSWORD = {"rpc-password", "The password a program has to give", ""};
const Text PASSWORD_FILE = {"password-file", "Take the password of the wallet from the first line of this file, and the password for programs from the second one", ""};

const std::string HIDDEN = "sldw passwords, hidden by Windows";

}

bool readArguments(int argc, const char* const argv[], Arguments& result) {
  po::options_description general("General options");
  command_line::add_arg(general, command_line::arg_help);
  command_line::add_arg(general, command_line::arg_version);
  po::options_description common("Wallet options");
  po::options_description making("To make a wallet file");
  po::options_description serving("To serve programs");
  const auto add = [](po::options_description& group, const auto&... options) { (command_line::add_arg(group, options), ...); };
  add(common, WALLET_FILE, PASSWORD, NODE_ADDRESS, NODE_HOST, NODE_PORT, TESTNET, SILENT, LOG_FILE, LOG_LEVEL, COMMAND, CLASSIC, NOCACHE);
  add(making, GENERATE, RESTORE_SEED, RESTORE_KEYS, RESTORE_LEGACY, VIEW_ONLY, SEED, SPEND_KEY, VIEW_KEY, LEGACY_KEY, ADDRESS, WALLET_NUMBER, ADDRESSES, SAVE_KEYS_BACKUP);
  add(serving, RPC_PORT, RPC_IP, RPC_USER, RPC_PASSWORD, PASSWORD_FILE);
  po::options_description all;
  all.add(general).add(common).add(making).add(serving);
  // They came with build 787. "--wallet" has always meant --wallet-file, and there are scripts with it
  all.onlyInFull({WALLET_NUMBER.name, PASSWORD_FILE.name, LOG_FILE.name, ADDRESSES.name, VIEW_ONLY.name, SAVE_KEYS_BACKUP.name});
  po::positional_options_description words;
  words.add(COMMAND.name, -1);

  po::variables_map given;
  po::store(po::command_line_parser(argc, argv).options(all).positional(words).run(), given);
  po::notify(given);
  const auto get = [&](const auto& option) { return command_line::get_arg(given, option); };

  if (get(command_line::arg_version)) {
    std::cout << CryptoNote::CRYPTONOTE_NAME << " wallet " << PROJECT_VERSION_LONG << std::endl;
    return false;
  }
  if (get(command_line::arg_help)) {
    std::cout << CryptoNote::CRYPTONOTE_NAME << " wallet " << PROJECT_VERSION_LONG << std::endl << std::endl
      << "sldw [options] [<command>]             the wallet for a person" << std::endl
      << "sldw --rpc-bind-port <port> [options]  the same for programs" << std::endl
#ifdef _WIN32
      << "sldw service                           the same as a service of Windows" << std::endl
#endif
      << std::endl << all << std::endl << "Commands:" << std::endl;
    WalletConsole::showCommands();
    return false;
  }

  result.openFile = get(WALLET_FILE);
  result.newFile = get(GENERATE);
  if (!result.openFile.empty() && !result.newFile.empty()) {
    throw std::runtime_error("only one of --generate-new-wallet and --wallet-file may be given");
  }
  for (const auto& [flag, kind] : {std::make_pair(&RESTORE_SEED, 's'), std::make_pair(&RESTORE_KEYS, 'k'), std::make_pair(&RESTORE_LEGACY, 'l'), std::make_pair(&VIEW_ONLY, 'r')}) {
    if (get(*flag)) {
      if (result.kind != 0) {
        throw std::runtime_error("only one of --restore-seed, --restore-keys, --restore-legacy and --view-only may be given");
      }
      result.kind = kind;
    }
  }
  if (result.kind != 0 && !result.openFile.empty()) {
    throw std::runtime_error("--wallet-file opens a wallet that is there already, a new file is named by --generate-new-wallet");
  }
  result.isPasswordGiven = command_line::has_arg(given, PASSWORD);
  result.password = result.isPasswordGiven ? get(PASSWORD) : std::string();
  result.seed = get(SEED);
  result.spendKey = get(SPEND_KEY);
  result.viewKey = get(VIEW_KEY);
  result.legacyKey = get(LEGACY_KEY);
  result.address = get(ADDRESS);
  result.walletNumber = get(WALLET_NUMBER);
  result.addresses = get(ADDRESSES);
  result.isBackupWanted = get(SAVE_KEYS_BACKUP);

  result.nodeHost = get(NODE_HOST).empty() ? "localhost" : get(NODE_HOST);
  result.nodePort = get(NODE_PORT) == 0 ? CryptoNote::RPC_DEFAULT_PORT : get(NODE_PORT);
  if (!get(NODE_ADDRESS).empty()) {
    if (!get(NODE_HOST).empty() || get(NODE_PORT) != 0) {
      throw std::runtime_error("the node is named twice, --daemon-address is enough");
    }
    if (!CryptoNote::parseNodeAddress(get(NODE_ADDRESS), result.nodeHost, result.nodePort)) {
      throw std::runtime_error("the address of the node is wrong: " + get(NODE_ADDRESS));
    }
  }
  result.isTestnet = get(TESTNET);
  result.isSilent = get(SILENT);
  result.logLevel = get(LOG_LEVEL);
  result.logFile = get(LOG_FILE).empty() ? Common::ReplaceExtenstion(argv[0], ".log") : get(LOG_FILE);
  if (command_line::has_arg(given, COMMAND)) {
    result.command = get(COMMAND);
  }

  result.isService = get(RPC_PORT) != 0;
  result.rpcPort = get(RPC_PORT);
  result.rpcIp = get(RPC_IP);
  result.rpcUser = get(RPC_USER);
  result.rpcPassword = get(RPC_PASSWORD);
  result.passwordFile = get(PASSWORD_FILE);
  if (result.isService && !result.command.empty()) {
    throw std::runtime_error("\"" + result.command[0] + "\": there are no commands together with --rpc-bind-port");
  }
  return true;
}

void readPasswords(Arguments& arguments) {
  if (arguments.passwordFile.empty()) {
    return;
  }
  std::string content;
  if (!Common::loadFileToString(arguments.passwordFile, content)) {
    throw std::runtime_error("cannot read " + arguments.passwordFile);
  }
  Common::replaceAll(content, "\r", "");
  if (content.starts_with(HIDDEN)) {
#ifdef _WIN32
    std::string hidden = content.substr(HIDDEN.size());
    Common::trim(hidden);
    content = WindowsService::unprotect(hidden);
#else
    throw std::runtime_error(arguments.passwordFile + " was made in Windows");
#endif
  }
  const size_t end = content.find('\n');
  const std::string first = content.substr(0, end);
  std::string second = end == std::string::npos ? std::string() : content.substr(end + 1);
  second = second.substr(0, second.find('\n'));
  if (!arguments.isPasswordGiven) {
    arguments.password = first;
    arguments.isPasswordGiven = true;
  }
  if (arguments.rpcPassword.empty()) {
    arguments.rpcPassword = second;
  }
}

#ifdef _WIN32
void writePasswords(const std::string& path, const std::string& password, const std::string& rpcPassword) {
  std::ofstream file(path, std::ios::trunc);
  file.close();
  WindowsService::hideFile(path);
  file.open(path, std::ios::trunc);
  file << HIDDEN << "\n" << WindowsService::protect(password + "\n" + rpcPassword) << "\n";
  file.close();
  if (!file) {
    throw std::runtime_error("cannot write to " + path);
  }
}
#endif
