// sldw - the wallet: for a person in the console, for programs by JSON-RPC, and the same as a service of Windows.
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "Arguments.h"
#include "Common/OnlyOne.h"
#include "Common/SignalHandler.h"
#include "CryptoNoteCore/Currency.h"
#include "HardwareKey/HardwareKey.h"
#include "Logging/LoggerManager.h"
#include "NodeRpcProxy/NodeRpcProxy.h"
#include "PasswordContainer.h"
#include "System/Event.h"
#include "System/IpAddress.h"
#include "Wallet/OpenWallet.h"
#include "Wallet/WalletErrors.h"
#include "WalletConsole.h"
#include "WalletMaker.h"
#include "WalletRpc/WalletServer.h"
#include "WindowsService/WindowsService.h"
#include "version.h"
#include "zrainbow.h"
#undef ERROR

using namespace CryptoNote;

namespace {

bool isWrongPassword(const std::system_error& e) { return e.code() == make_error_code(error::WRONG_PASSWORD); }

// For people: what the library says is too short here
std::string explain(const std::exception& e) {
  const auto* error = dynamic_cast<const std::system_error*>(&e);
  return error != nullptr && isWrongPassword(*error) ? "this is not the password of the wallet, or the file is damaged" : e.what();
}

void startLog(Logging::LoggerManager& log, const Arguments& arguments) {
  Common::JsonValue settings(Common::JsonValue::OBJECT);
  settings.insert("globalLevel", static_cast<int64_t>(arguments.logLevel));
  Common::JsonValue& loggers = settings.insert("loggers", Common::JsonValue::ARRAY);
  Common::JsonValue& file = loggers.pushBack(Common::JsonValue::OBJECT);
  file.insert("type", "file");
  file.insert("filename", arguments.logFile);
  file.insert("level", static_cast<int64_t>(Logging::TRACE));
  log.configure(settings);
}

void connect(NodeRpcProxy& node) {
  std::promise<std::error_code> started;
  node.init([&](std::error_code result) { started.set_value(result); });
  if (const std::error_code error = started.get_future().get()) {
    throw std::runtime_error("the connection with the node cannot begin: " + error.message());
  }
}

Crypto::Hash askKey(const std::string& record) {
  std::cout << "This wallet is locked with a hardware key. Follow the window of Windows and the screen of the key." << std::endl;
  return HardwareKey::secretOf(record);
}

void openWallet(OpenWallet& wallet, ChosenWallet& chosen) {
  std::cout << "Opening " << chosen.path << "..." << std::endl;
  // Scripts start one after another, and the one before may be only leaving
  const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (int attempt = 1;; ++attempt) {
    try {
      wallet.open(chosen.path, chosen.password);
      break;
    } catch (const Common::TakenByAnother&) {
      if (std::chrono::steady_clock::now() > giveUp) {
        throw;
      }
      --attempt;
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    } catch (const std::system_error& e) {
      if (!isWrongPassword(e) || chosen.isPasswordGiven || attempt == 3) {
        throw;
      }
      std::cout << red << explain(e) << grey << std::endl;
      Tools::PasswordContainer typed;
      if (!typed.read_password(false, "Password: ")) {
        throw;
      }
      chosen.password = typed.password();
    }
  }

  if (wallet.keptCopy()) {
    std::cout << teal << "The file was made by an older program, old programs will not open it after this one. A copy for them is kept: " << *wallet.keptCopy() << grey << std::endl
      << "The scale has changed since build 782: 1 coin of old programs is shown as 100. It is the same money." << std::endl;
  }
  std::cout << "The wallet is open: " << green << (wallet->getAddressCount() == 0 ? "there are no addresses in it" : wallet->getAddress(0)) << grey << std::endl;
  if (wallet->isViewOnly()) {
    std::cout << "It only looks: it sees what comes in, but not what is spent, and has no key to spend." << std::endl;
  }
}

void closeWallet(OpenWallet& wallet, NodeRpcProxy& node) {
  std::cout << "Saving the wallet..." << std::endl;
  // The wallet would wait for the answers it has asked for. If the node is silent, that is longer than Windows gives to a window that is being closed
  node.shutdown();
  try {
    wallet.close();
  } catch (const std::exception& e) {
    throw std::runtime_error(std::string("THE WALLET IS NOT SAVED: ") + e.what() +
      "\nWhat was sent or received since the last saving will be found in the chain again, comments to your payments may be lost.");
  }
  std::cout << green << "The wallet is saved and closed" << grey << std::endl;
}

void talk(const Arguments& arguments, const Currency& currency, System::Dispatcher& dispatcher, Logging::LoggerManager& log) {
  ChosenWallet chosen;
  if (!chooseWallet(arguments, currency, dispatcher, chosen)) {
    return;
  }
  NodeRpcProxy node(arguments.nodeHost, arguments.nodePort);
  connect(node);
  OpenWallet wallet(dispatcher, currency, node);
  wallet.askDevice = askKey;
  openWallet(wallet, chosen);
  if (wallet->getAddressCount() == 0) {
    throw std::runtime_error("a person has nothing to do with a wallet without addresses, serve it to programs: --rpc-bind-port");
  }

  WalletConsole::Settings settings;
  settings.isPasswordGiven = chosen.isPasswordGiven;
  settings.isSilent = arguments.isSilent;
  settings.nodeHost = arguments.nodeHost;
  settings.nodePort = arguments.nodePort;
  settings.command = arguments.command;
  WalletConsole console(dispatcher, currency, log, wallet, settings);
  Tools::SignalHandler::install([&] { console.stop(); });
  console.run();
  closeWallet(wallet, node);
  Tools::SignalHandler::install([] {});
}

// Whoever can send requests to the port controls the money. On this computer it has always been possible without a password, and scripts count on it.
void checkService(const Arguments& arguments) {
  if (arguments.rpcPassword.empty()) {
    const auto ip = System::IpAddress::parse(arguments.rpcIp);
    if (!ip || !ip->isLoopback()) {
      throw std::runtime_error("--rpc-password is needed, or --password-file with it: " + arguments.rpcIp + " can be reached from other computers, and whoever sends requests there controls the money");
    }
    std::cout << khaki << "There is no --rpc-password: every program of this computer can take the money" << grey << std::endl;
  }
  if (arguments.kind == 0 && arguments.newFile.empty() && arguments.openFile.empty()) {
    throw std::runtime_error("name the wallet: --wallet-file");
  }
}

using OnRunning = std::function<void(std::function<void()> stop)>;

void serve(const Arguments& arguments, const Currency& currency, System::Dispatcher& dispatcher, Logging::LoggerManager& log, bool isWithoutPeople, const OnRunning& onRunning) {
  checkService(arguments);
  ChosenWallet chosen;
  if (!chooseWallet(arguments, currency, dispatcher, chosen)) {
    return;
  }
  Logging::LoggerRef logger(log, "sldw");
  NodeRpcProxy node(arguments.nodeHost, arguments.nodePort);
  connect(node);
  OpenWallet wallet(dispatcher, currency, node);
  if (!isWithoutPeople) {
    wallet.askDevice = askKey;
  }
  openWallet(wallet, chosen);
  wallet.onSavingFailed = [&](const std::string& what) { logger(Logging::ERROR) << "The wallet could not be saved: " << what; };

  WalletServer server(dispatcher, currency, wallet, log);
  try {
    server.start(arguments.rpcIp, arguments.rpcPort, arguments.rpcUser, arguments.rpcPassword);
  } catch (const std::exception& e) {
    throw std::runtime_error("cannot serve on " + arguments.rpcIp + ":" + std::to_string(arguments.rpcPort) + ": " + e.what());
  }
  logger(Logging::INFO) << "Serving " << chosen.path << " on " << arguments.rpcIp << ":" << arguments.rpcPort;
  std::cout << "Serving on " << arguments.rpcIp << ":" << arguments.rpcPort << ". Ctrl+C stops it" << std::endl;

  System::Event stopped(dispatcher);
  onRunning([&] { dispatcher.remoteSpawn([&] { stopped.set(); }); });
  stopped.wait();
  server.stop();
  closeWallet(wallet, node);
  logger(Logging::INFO) << "The wallet is saved and closed";
}

int run(int argc, const char* const argv[], const OnRunning* asService) {
  Arguments arguments;
  if (!readArguments(argc, argv, arguments)) {
    return 0;
  }
  readPasswords(arguments);
  std::cout << cyan << CRYPTONOTE_NAME << " wallet " << PROJECT_VERSION_LONG << grey << std::endl;
  Logging::LoggerManager log;
  startLog(log, arguments);
  try {
    const Currency currency = CurrencyBuilder(log).testnet(arguments.isTestnet).currency();
    System::Dispatcher dispatcher;
    if (asService != nullptr) {
      serve(arguments, currency, dispatcher, log, true, *asService);
    } else if (arguments.isService) {
      serve(arguments, currency, dispatcher, log, false, [](std::function<void()> stop) { Tools::SignalHandler::install(std::move(stop)); });
    } else {
      talk(arguments, currency, dispatcher, log);
    }
  } catch (const std::exception& e) {
    Logging::LoggerRef(log, "sldw")(Logging::ERROR) << explain(e);
    throw;
  }
  return 0;
}

#ifdef _WIN32
// ---------------------------------------------------------------------------------------------------------------------
// THE SERVICE OF WINDOWS
// ---------------------------------------------------------------------------------------------------------------------

Arguments argumentsOf(const std::vector<std::string>& options) {
  std::vector<const char*> words{"sldw"};
  for (const std::string& option : options) {
    words.push_back(option.c_str());
  }
  Arguments arguments;
  if (!readArguments(static_cast<int>(words.size()), words.data(), arguments)) {
    throw std::runtime_error("this is not for a service");
  }
  return arguments;
}

int serviceWork(const std::vector<std::string>& options, const WindowsService::OnRunning& onRunning) {
  const std::string program = WindowsService::programPath();
  std::vector<const char*> words{program.c_str()};
  for (const std::string& option : options) {
    words.push_back(option.c_str());
  }
  return run(static_cast<int>(words.size()), words.data(), &onRunning);
}

// The passwords are asked for now and hidden in a file: nobody will be there to type them when the computer starts, and the command line of a
// service can be read by everybody
std::vector<std::string> servicePrepare(const std::vector<std::string>& given) {
  Arguments arguments = argumentsOf(given);
  if (arguments.openFile.empty() || arguments.rpcPort == 0) {
    throw std::runtime_error("name the wallet and the port: sldw service install --wallet-file <file> --rpc-bind-port <port>");
  }
  readPasswords(arguments);
  Logging::LoggerManager log;
  const Currency currency = CurrencyBuilder(log).testnet(arguments.isTestnet).currency();
  System::Dispatcher dispatcher;
  ChosenWallet chosen;
  chooseWallet(arguments, currency, dispatcher, chosen);
  chosen.path = std::filesystem::absolute(chosen.path).lexically_normal().string();
  if (arguments.rpcPassword.empty()) {
    Tools::PasswordContainer typed;
    if (!typed.read_password(true, "Make up a password for the programs that will use the service: ") || typed.password().empty()) {
      throw std::runtime_error("the password for programs was not given");
    }
    arguments.rpcPassword = typed.password();
  }
  {
    // Better to find out now that the password is wrong
    NodeRpcProxy node(arguments.nodeHost, arguments.nodePort);
    connect(node);
    OpenWallet wallet(dispatcher, currency, node);
    openWallet(wallet, chosen);
    closeWallet(wallet, node);
  }

  const std::string passwords = chosen.path + ".service";
  writePasswords(passwords, chosen.password, arguments.rpcPassword);
  std::vector<std::string> options = {"--wallet-file", chosen.path, "--password-file", passwords, "--log-file", chosen.path + ".log", "--log_level", std::to_string(arguments.logLevel),
    "--daemon-host", arguments.nodeHost, "--daemon-port", std::to_string(arguments.nodePort), "--rpc-bind-ip", arguments.rpcIp, "--rpc-bind-port", std::to_string(arguments.rpcPort)};
  if (!arguments.rpcUser.empty()) {
    options.insert(options.end(), {"--rpc-user", arguments.rpcUser});
  }
  if (arguments.isTestnet) {
    options.push_back("--testnet");
  }
  return options;
}

WindowsService::Places servicePlaces(const std::vector<std::string>& options) {
  const Arguments arguments = argumentsOf(options);
  WindowsService::Places places;
  places.folder = std::filesystem::path(arguments.openFile).parent_path().string();
  places.files = {arguments.passwordFile};
  places.log = arguments.logFile;
  return places;
}

int serviceMain(const std::string& command, const std::vector<std::string>& options) {
  WindowsService::Service service;
  service.name = "sldwsvc";
  service.title = "Soldo wallet";
  service.text = "Keeps a Soldo wallet open for programs that take and send payments by JSON-RPC.";
  service.who = "The wallet";
  service.call = "sldw service";
  service.words = {"service", "run"};
  service.advice = "Most often the wallet is open in another sldw";
  service.work = serviceWork;
  service.prepare = servicePrepare;
  service.places = servicePlaces;
  service.farewell = [](const WindowsService::Places& places) {
    return "It has the rights to the whole folder " + places.folder + ", keep no other wallets there.\nThe log is " + places.log +
      "\nThe passwords are hidden in " + places.files[0] + ": it is of no use on another computer, but administrators of this one can open the wallet with it.";
  };
  service.removed = [](const std::vector<std::string>& options) {
    std::error_code ignore;
    std::filesystem::remove(argumentsOf(options).passwordFile, ignore);
  };

  int exitCode = 0;
  if (WindowsService::execute(service, command, options, exitCode)) {
    return exitCode;
  }
  std::cout << "The wallet as a Windows service for programs, " << PROJECT_VERSION_LONG << "\n\n"
    "  sldw service install --wallet-file <file> --rpc-bind-port <port> [options]\n"
    "                                put it in and start it. The passwords are asked for\n"
    "  sldw service uninstall        take it out, the wallet stays\n"
    "  sldw service start, sldw service stop\n"
    "  sldw service status           what it is doing, where the wallet and the log are\n"
    "  sldw service run [options]    the same without installing, to try. Ctrl+C stops it\n\n"
    "Everything but status and run needs the rights of an administrator." << std::endl;
  return command.empty() || command == "help" ? 0 : 1;
}
#endif

}

int main(int argc, char* argv[]) {
  try {
#ifdef _WIN32
    if (argc > 1 && std::string(argv[1]) == "service") {
      return serviceMain(argc > 2 ? argv[2] : "", std::vector<std::string>(argv + std::min(argc, 3), argv + argc));
    }
#endif
    return run(argc, argv, nullptr);
  } catch (const std::exception& e) {
    std::cerr << "Error: " << explain(e) << std::endl;
  }
  return 1;
}
