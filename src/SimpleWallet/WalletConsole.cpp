#include "WalletConsole.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <type_traits>

#include "Common/ConsoleTools.h"
#include "Common/JsonValue.h"
#include "Common/ScopeExit.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteBasicImpl.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/TransactionExtra.h"
#include "HardwareKey/HardwareKey.h"
#include "NodeRpcProxy/NodeRpcProxy.h"
#include "PasswordContainer.h"
#include "Rpc/CoreRpcServerCommandsDefinitions.h"
#include "Rpc/HttpClient.h"
#include "System/EventLock.h"
#include "System/RemoteContext.h"
#include "System/Timer.h"
#include "Wallet/WalletErrors.h"
#include "Wallet/WalletKeys.h"
#include "WalletWords.h"
#include "crypto/crypto.h"
#include "mnemonics/Phrase.h"
#include "zrainbow.h"
#undef ERROR

using namespace CryptoNote;
using namespace std::chrono_literals;

namespace {

// Among so many coins of others the real one hides, if nothing else is said
constexpr uint64_t DEFAULT_ANONYMITY = 5;
constexpr int AMOUNT_WIDTH = 20;

std::string timeText(uint64_t timestamp) {
  const time_t time = static_cast<time_t>(timestamp);
  char text[32] = "";
  if (const std::tm* local = std::localtime(&time)) {
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", local);
  }
  return text;
}

bool isConfirmed(const WalletTransaction& transaction) { return transaction.blockHeight != WALLET_UNCONFIRMED_TRANSACTION_HEIGHT; }

std::string paymentIdOf(const WalletTransaction& transaction) {
  Crypto::Hash id;
  return getPaymentIdFromTxExtra(Common::asBinaryArray(transaction.extra), id) && id != NULL_HASH ? Common::podToHex(id) : std::string();
}

bool isNumber(const std::string& text) {
  return !text.empty() && text.size() < 10 && std::all_of(text.begin(), text.end(), [](unsigned char symbol) { return std::isdigit(symbol) != 0; });
}

// A sum like 0.00000001 was written before build 782. The other sums next to it were too, and they mean a hundred times more than now
std::string oldScale(const std::string& sum) {
  const size_t point = sum.find('.');
  return point == std::string::npos || sum.size() - point - 1 <= CryptoNote::parameters::CRYPTONOTE_DISPLAY_DECIMAL_POINT ? std::string()
    : ". There are 6 digits after the point since build 782, there were 8. If this was written for an older program, 1 coin of then is 100 now: multiply the fee and the amounts by 100";
}

void complain(const std::string& what) { std::cout << red << what << grey << std::endl; }

// A table opened in a spreadsheet takes what begins like this for a formula, and the comments are written by strangers
std::string cell(std::string text) {
  if (!text.empty() && std::string("=+-@\t\r").find(text[0]) != std::string::npos) {
    text.insert(0, "'");
  }
  Common::replaceAll(text, "\"", "\"\"");
  return '"' + text + '"';
}

}

struct WalletConsole::Command {
  std::string name;
  void (WalletConsole::*handler)(const Arguments&);
  std::string help;
};

struct WalletConsole::Payment {
  TransactionParameters parameters;
  // Of the amounts and the fee
  uint64_t total = 0;
  // What a site answered for a name: by the address
  std::vector<std::pair<std::string, std::string>> fromSites;
};

WalletConsole::WalletConsole(System::Dispatcher& dispatcher, const Currency& currency, Logging::LoggerManager& log, OpenWallet& wallet, Settings settings) :
  m_dispatcher(dispatcher), m_currency(currency), m_log(log), m_settings(std::move(settings)), m_wallet(wallet), m_stop(dispatcher) {
  for (const Command& command : commands()) {
    m_console.setHandler(command.name, [this, handler = command.handler](const Arguments& args) {
      try {
        (this->*handler)(args);
      } catch (const std::exception& e) {
        complain(e.what());
      }
      return true;
    }, command.help);
  }
}

template <typename Action>
auto WalletConsole::inWallet(Action action) -> decltype(action()) {
  using Result = decltype(action());
  const auto promise = std::make_shared<std::promise<Result>>();
  std::future<Result> result = promise->get_future();
  m_dispatcher.remoteSpawn([this, promise, &action] {
    try {
      System::EventLock lock(m_wallet.free());
      if constexpr (std::is_void_v<Result>) {
        action();
        promise->set_value();
      } else {
        promise->set_value(action());
      }
    } catch (...) {
      promise->set_exception(std::current_exception());
    }
  });
  return result.get();
}

// ---------------------------------------------------------------------------------------------------------------------
// FROM BEGINNING TO END
// ---------------------------------------------------------------------------------------------------------------------

void WalletConsole::run() {
  m_wallet.onTransaction = [this](const WalletTransaction& transaction) {
    if (m_isChainRead && m_isTalking && !m_settings.isSilent) {
      tell(transaction);
    }
  };
  m_wallet.onSavingFailed = [](const std::string& what) { complain("\nThe wallet could not be saved: " + what); };

  std::mutex mutex;
  bool isOver = false;
  std::optional<Common::Console::Asking> asking;
  {
    System::RemoteContext<void> talk(m_dispatcher, [&] {
      {
        const std::lock_guard lock(mutex);
        asking.emplace();
      }
      Tools::ScopeExit leave([&] {
        const std::lock_guard lock(mutex);
        isOver = true;
        stop();
      });
      waitForChain();
      if (!m_settings.command.empty() && !m_isStopping) {
        m_isPersonThere = Common::Console::isKeyboard() && !m_settings.isPasswordGiven;
        m_console.runCommand(m_settings.command);
      }
      if (!m_isStopping) {
        m_isPersonThere = Common::Console::isKeyboard();
        m_isTalking = true;
        // With a file or nothing instead of a keyboard it does what is there and leaves
        m_console.leaveAtEnd();
        m_console.start(false, m_wallet->getAddress(0).substr(0, 9) + " >> ", Common::Console::Color::Yellow);
      }
    });
    m_stop.wait();
    for (;;) {
      m_console.requestStop();
      {
        const std::lock_guard lock(mutex);
        if (isOver) {
          break;
        }
        // There may be a question on the screen
        if (asking) {
          asking->giveUp();
        }
      }
      // The last command may still need the wallet, so this thread goes on serving it
      System::Timer(m_dispatcher).sleep(20ms);
    }
    talk.get();
  }

  m_wallet.onTransaction = nullptr;
}

void WalletConsole::stop() {
  m_isStopping = true;
  m_dispatcher.remoteSpawn([this] { m_stop.set(); });
}

void WalletConsole::tell(const WalletTransaction& transaction) {
  // Of what has just been sent the command itself tells
  if (transaction.state != WalletTransactionState::SUCCEEDED || transaction.totalAmount == 0 || (transaction.totalAmount < 0 && !isConfirmed(transaction))) {
    return;
  }
  std::cout << "\r" << colourOf(transaction)
    << (isConfirmed(transaction) ? "block " + std::to_string(transaction.blockHeight) : std::string("waits for a block")) << "  " << Common::podToHex(transaction.hash) << "  "
    << signedAmount(transaction.totalAmount) << std::endl;
  if (transaction.totalAmount > 0) {
    for (const std::string& message : transaction.messages) {
      std::cout << cyan << "  " << Common::printable(message) << std::endl;
    }
  }
  std::cout << yellow << m_wallet->getAddress(0).substr(0, 9) << " >> " << grey << std::flush;
}

// Works in the thread of the console
void WalletConsole::waitForChain() {
  m_isChainRead = false;
  const auto begin = std::chrono::steady_clock::now();
  bool isShown = false;
  while (!m_isStopping) {
    const auto [have, all] = inWallet([this] { return std::make_pair(m_wallet->getBlockCount(), m_wallet.node().getLocalBlockCount()); });
    if (all > 0 && have >= all) {
      m_isChainRead = true;
      if (isShown) {
        std::cout << "\rBlock " << have - 1 << " of " << have - 1 << std::endl;
      }
      return;
    }
    if (all == 0 && std::chrono::steady_clock::now() - begin > 5s) {
      complain("The node at " + m_settings.nodeHost + ":" + std::to_string(m_settings.nodePort) + " does not answer or is not ready yet.");
      std::cout << "The wallet will go on by itself as soon as it can. Until then it does not know of new payments." << std::endl;
      m_isChainRead = true;
      return;
    }
    if (all > 0) {
      isShown = true;
      std::cout << "\rBlock " << have << " of " << all - 1 << std::flush;
    }
    std::this_thread::sleep_for(100ms);
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// COMMANDS
// ---------------------------------------------------------------------------------------------------------------------

const std::vector<WalletConsole::Command>& WalletConsole::commands() {
  static const std::vector<Command> all = {
    {"address", &WalletConsole::address, "Show the addresses. address new [name] - one more, the seed brings it back too; address name <number> <name>; "
      "address find <count> - look for so many more after the seed was typed in"},
    {"balance", &WalletConsole::balance, "How much money there is"},
    {"transfer", &WalletConsole::transfer, "transfer [<anonymity>] <to> <amount> [<to> <amount> ...] [-p payment_id] [-f fee] [-m comment] [-ttl minutes] [-from number]"
      " - Send money. <to> is an address or a name from the contacts. <anonymity> is how many coins of others hide yours, 5 if it is left out. "
      "A comment is read only by the one who gets the money. With -ttl there is no fee, and the payment disappears after that time if no block has taken it. "
      "-from spends the money of one address only"},
    {"optimize", &WalletConsole::optimize, "optimize [<anonymity>] - Join small coins into big ones, it is free. After that big sums go in one payment"},
    {"list", &WalletConsole::list, "list [<count>] - All the payments, or so many last ones"},
    {"incoming", &WalletConsole::incoming, "incoming [<count>] - What has come"},
    {"outgoing", &WalletConsole::outgoing, "outgoing [<count>] - What was sent"},
    {"payments", &WalletConsole::payments, "payments <payment_id> [<payment_id> ...] - What has come with these payment IDs"},
    {"comments", &WalletConsole::comments, "Comments to payments, theirs and yours"},
    {"csv", &WalletConsole::csv, "csv [<file>] - Write the payments into a table"},
    {"contacts", &WalletConsole::contacts, "Addresses you send to. contacts add <name> <address> [<payment_id>]; contacts remove <name>"},
    {"seed", &WalletConsole::seed, "Show the 25 words that bring the wallet back"},
    {"keys", &WalletConsole::keys, "Show the secret keys"},
    {"paper", &WalletConsole::paper, "Make another wallet, only to write it down on paper"},
    {"paper_prn", &WalletConsole::paperToFile, "The same into a text file"},
    {"height", &WalletConsole::height, "How far the wallet and the node have read the chain"},
    {"top", &WalletConsole::lastBlock, "The number of the last block of the node, for scripts"},
    {"bc_height", &WalletConsole::lastBlock, "The same as top"},
    {"reset", &WalletConsole::reset, "Look through the whole chain again. Comments and names stay"},
    {"save", &WalletConsole::saveNow, "Save the wallet now. It is saved after every payment and at the exit anyway"},
    {"pass", &WalletConsole::password, "Change the password"},
    {"hardware_key", &WalletConsole::hardwareKey, "hardware_key on - From now on the file opens only with a hardware key and the password: Trezor, YubiKey or another one with FIDO2. "
      "hardware_key off - With the password alone again"},
    {"start_mining", &WalletConsole::startMining, "start_mining [<threads>] - The node will mine to this wallet"},
    {"stop_mining", &WalletConsole::stopMining, "The node will stop mining"},
    {"silent", &WalletConsole::silent, "Say nothing about new payments, or say again"},
    {"log", &WalletConsole::logLevel, "log <level> - How much is written to the log, 0-4"},
    {"help", &WalletConsole::help, "Show this help"},
    {"exit", &WalletConsole::exit, "Save the wallet and leave"},
  };
  return all;
}

std::string WalletConsole::signedAmount(int64_t sum) const { return (sum >= 0 ? "+" : "") + m_currency.formatAmount(sum); }

// Bright is only what a miner has won in the lottery, not a big sum: what is big depends on the price and on the scale
WalletConsole::Colour WalletConsole::colourOf(const WalletTransaction& transaction) const {
  if (transaction.totalAmount <= 0) {
    return transaction.totalAmount < 0 ? maroon : grey;
  }
  return transaction.isBase && isConfirmed(transaction) && m_currency.isPrize(transaction.blockHeight, static_cast<uint64_t>(transaction.totalAmount)) ? lime : green;
}

bool WalletConsole::askPassword() {
  if (m_settings.isPasswordGiven || !m_isPersonThere) {
    return true;
  }
  // The wallet may stand open on somebody's table
  for (int attempt = 0; attempt < 3; ++attempt) {
    Tools::PasswordContainer typed;
    if (!typed.read_password(false, "Password of the wallet: ")) {
      break;
    }
    if (typed.password() == m_wallet.password()) {
      return true;
    }
    complain("This is not the password");
  }
  complain("Nothing is done");
  return false;
}

std::vector<WalletConsole::Transaction> WalletConsole::history() {
  return inWallet([this] {
    std::vector<Transaction> result(m_wallet->getTransactionCount());
    for (size_t i = 0; i < result.size(); ++i) {
      result[i].transaction = m_wallet->getTransaction(i);
      result[i].transfers.reserve(m_wallet->getTransactionTransferCount(i));
      for (size_t k = 0; k < m_wallet->getTransactionTransferCount(i); ++k) {
        result[i].transfers.push_back(m_wallet->getTransactionTransfer(i, k));
      }
    }
    return result;
  });
}

std::set<std::string> WalletConsole::myAddresses() {
  return inWallet([this] {
    std::set<std::string> result;
    for (size_t i = 0; i < m_wallet->getAddressCount(); ++i) {
      result.insert(m_wallet->getAddress(i));
    }
    return result;
  });
}

void WalletConsole::address(const Arguments& args) {
  if (args.empty()) {
    inWallet([this] {
      std::cout << std::endl;
      const size_t count = m_wallet->getAddressCount();
      for (size_t i = 0; i < count; ++i) {
        const std::string text = m_wallet->getAddress(i);
        const uint32_t number = m_wallet->getAddressNumber(i);
        std::cout << std::setw(4) << (number == WALLET_FOREIGN_ADDRESS ? std::string("-") : std::to_string(number)) << "  " << green << text << grey;
        if (count > 1) {
          std::cout << "  " << std::setw(AMOUNT_WIDTH) << amount(m_wallet->getActualBalance(text) + m_wallet->getPendingBalance(text));
        }
        std::cout << "  " << Common::printable(m_wallet->getAddressLabel(i)) << std::endl;
      }
      if (count > 1) {
        std::cout << std::endl << "Whoever sees two of these addresses sees by their second half that they are of one wallet." << std::endl;
      }
    });
    return;
  }

  if (args[0] == "new" && args.size() <= 2) {
    const std::string made = inWallet([&] {
      const std::string result = m_wallet->createNextAddress();
      if (args.size() == 2) {
        m_wallet->setAddressLabel(m_wallet->getAddressCount() - 1, args[1]);
      }
      m_wallet.save();
      return result;
    });
    std::cout << green << made << grey << std::endl;
  } else if (args[0] == "name" && args.size() == 3 && isNumber(args[1])) {
    inWallet([&] {
      for (size_t i = 0; i < m_wallet->getAddressCount(); ++i) {
        if (m_wallet->getAddressNumber(i) == static_cast<uint32_t>(std::stoul(args[1]))) {
          m_wallet->setAddressLabel(i, args[2]);
          m_wallet.save();
          return;
        }
      }
      throw std::runtime_error("There is no address with the number " + args[1]);
    });
  } else if (args[0] == "find" && args.size() == 2 && isNumber(args[1]) && std::stoul(args[1]) >= 1 && std::stoul(args[1]) <= 100000) {
    const uint32_t before = inWallet([&] {
      const uint32_t known = m_wallet->notes().nextAddress;
      m_wallet->restoreAddresses(known + static_cast<uint32_t>(std::stoul(args[1])));
      return known;
    });
    waitForChain();
    const uint32_t after = inWallet([&] {
      const uint32_t left = m_wallet->dropUnusedAddresses(before);
      m_wallet.save();
      return left;
    });
    std::cout << (after > before ? "Found, there are " + std::to_string(after) + " addresses now" : std::string("None of them has ever got anything")) << std::endl;
  } else {
    complain("use: address, address new [name], address name <number> <name>, address find <count>");
  }
}

void WalletConsole::balance(const Arguments&) {
  const auto [actual, pending, isLooking] = inWallet([this] { return std::make_tuple(m_wallet->getActualBalance(), m_wallet->getPendingBalance(), m_wallet->isViewOnly()); });
  if (isLooking) {
    std::cout << "It has come in all: " << green << amount(actual + pending) << grey << ". This wallet does not see what was spent" << std::endl;
  } else {
    std::cout << "Available balance: " << green << amount(actual) << grey << ", locked amount: " << amount(pending) << std::endl;
  }
}

bool WalletConsole::parse(const Arguments& args, Payment& payment) {
  TransactionParameters& parameters = payment.parameters;
  parameters.mixIn = DEFAULT_ANONYMITY;
  parameters.fee = m_currency.minimumFee();
  std::string paymentId;
  std::vector<std::string> comments;
  bool isFeeGiven = false;

  const std::vector<WalletContact> contacts = inWallet([this] { return m_wallet->notes().contacts; });
  size_t next = 0;
  // The number may be left out, then the address comes first
  if (!args.empty() && isNumber(args[0])) {
    parameters.mixIn = std::stoul(args[0]);
    next = 1;
  }
  const auto addPaymentId = [&](const std::string& id) {
    if (!paymentId.empty() && paymentId != id) {
      throw std::runtime_error("A payment has one payment ID, and here are two of them");
    }
    paymentId = id;
  };

  while (next < args.size()) {
    const std::string& name = args[next++];
    if (next == args.size()) {
      throw std::runtime_error("Something is missing after " + name);
    }
    const std::string& value = args[next++];

    if (name == "-p") {
      addPaymentId(value);
    } else if (name == "-f") {
      isFeeGiven = true;
      if (!m_currency.parseAmount(value, parameters.fee) || parameters.fee < m_currency.minimumFee()) {
        throw std::runtime_error("The fee is wrong: " + value + ", the least one is " + amount(m_currency.minimumFee()) + oldScale(value) + ". Nothing was sent");
      }
    } else if (name == "-m") {
      comments.push_back(value);
    } else if (name == "-ttl") {
      const uint64_t longest = m_currency.mempoolTxLiveTime() / 60;
      if (!isNumber(value) || std::stoul(value) < 1 || std::stoul(value) > longest) {
        throw std::runtime_error("The time to live is from 1 to " + std::to_string(longest) + " minutes");
      }
      parameters.ttl = static_cast<uint64_t>(std::time(nullptr)) + std::stoul(value) * 60;
    } else if (name == "-from") {
      parameters.sourceAddresses = {inWallet([&] {
        for (size_t i = 0; i < m_wallet->getAddressCount(); ++i) {
          if (m_wallet->getAddress(i) == value || (isNumber(value) && m_wallet->getAddressNumber(i) == std::stoul(value))) {
            return m_wallet->getAddress(i);
          }
        }
        throw std::runtime_error("There is no address " + value + " in the wallet");
      })};
    } else {
      WalletOrder order{name, 0};
      if (!m_currency.parseAmount(value, order.amount) || order.amount == 0) {
        throw std::runtime_error("The amount is wrong: " + value + oldScale(value) + ". Nothing was sent");
      }
      AccountPublicAddress ignore;
      if (!m_currency.parseAccountAddressString(name, ignore)) {
        const auto contact = std::find_if(contacts.begin(), contacts.end(), [&](const WalletContact& known) { return known.name == name; });
        if (contact != contacts.end()) {
          order.address = contact->address;
          if (!contact->paymentId.empty()) {
            addPaymentId(contact->paymentId);
          }
        } else if (name.find('.') != std::string::npos) {
          order.address = inWallet([&] { return askSite(name); });
          payment.fromSites.emplace_back(order.address, name);
        } else {
          throw std::runtime_error("\"" + name + "\" is neither an address nor a name from the contacts");
        }
      }
      parameters.destinations.push_back(order);
    }
  }

  if (parameters.destinations.empty()) {
    throw std::runtime_error("Say whom to send to and how much: transfer <address> <amount>");
  }
  if (parameters.ttl != 0) {
    if (isFeeGiven) {
      throw std::runtime_error("A payment has either a fee or a time to live");
    }
    parameters.fee = 0;
  }
  if (!paymentId.empty()) {
    BinaryArray extra;
    if (!createTxExtraWithPaymentId(paymentId, extra)) {
      throw std::runtime_error("The payment ID is wrong: " + paymentId + ", it has 64 characters 0-9 and a-f");
    }
    parameters.extra = Common::asString(extra);
  }
  payment.total = parameters.fee;
  for (const WalletOrder& order : parameters.destinations) {
    for (const std::string& comment : comments) {
      parameters.messages.push_back({comment, order.address});
    }
    if (payment.total + order.amount < payment.total) {
      throw std::runtime_error("There is not so much money in the world");
    }
    payment.total += order.amount;
  }
  parameters.changeDestination = parameters.sourceAddresses.empty() ? inWallet([this] { return m_wallet->getAddress(0); }) : parameters.sourceAddresses[0];
  return true;
}

// Shows what is going to be sent, as it was understood
bool WalletConsole::confirm(const Payment& payment) {
  const TransactionParameters& parameters = payment.parameters;
  const std::vector<WalletContact> contacts = inWallet([this] { return m_wallet->notes().contacts; });
  std::cout << std::endl << yellow << "You are going to send:" << grey << std::endl;
  for (const WalletOrder& order : parameters.destinations) {
    std::cout << "  " << std::setw(AMOUNT_WIDTH) << amount(order.amount) << "  to " << order.address;
    for (const WalletContact& contact : contacts) {
      if (contact.address == order.address) {
        std::cout << "  " << green << Common::printable(contact.name) << grey;
        break;
      }
    }
    std::cout << std::endl;
  }
  for (const auto& [address, site] : payment.fromSites) {
    complain("  " + address.substr(0, 9) + "... is what the site answered for " + site + ". Anybody on the way could change it: compare the address");
  }
  std::cout << "  " << std::setw(AMOUNT_WIDTH) << amount(parameters.fee) << "  fee, change of less than " << amount(m_currency.defaultDustThreshold()) << " goes to the miner too" << std::endl
    << "  " << std::setw(AMOUNT_WIDTH) << amount(payment.total) << "  in all" << std::endl;
  if (!parameters.extra.empty()) {
    Crypto::Hash id;
    if (getPaymentIdFromTxExtra(Common::asBinaryArray(parameters.extra), id)) {
      std::cout << "  payment ID " << Common::podToHex(id) << std::endl;
    }
  }
  for (size_t i = 0; i < parameters.messages.size() && parameters.messages[i].address == parameters.messages[0].address; ++i) {
    std::cout << "  comment: " << Common::printable(parameters.messages[i].message) << std::endl;
  }
  if (parameters.ttl != 0) {
    std::cout << "  it disappears at " << timeText(parameters.ttl) << ", unless a block takes it before" << std::endl;
  }
  if (parameters.mixIn == 0) {
    std::cout << maroon << "  without anonymity: everybody sees which of your coins are spent" << grey << std::endl;
  } else {
    std::cout << "  hidden among " << parameters.mixIn << " coins of others" << std::endl;
  }
  return askYesNo("Is it right?");
}

void WalletConsole::transfer(const Arguments& args) {
  if (inWallet([this] { return m_wallet->isViewOnly(); })) {
    complain("This wallet only looks, it has no key to spend");
    return;
  }
  Payment payment;
  if (!parse(args, payment)) {
    return;
  }

  const std::vector<std::string>& sources = payment.parameters.sourceAddresses;
  const auto [available, locked] = inWallet([&] {
    return sources.empty() ? std::make_pair(m_wallet->getActualBalance(), m_wallet->getPendingBalance())
      : std::make_pair(m_wallet->getActualBalance(sources[0]), m_wallet->getPendingBalance(sources[0]));
  });
  if (payment.total > available) {
    complain("Not enough money: " + amount(payment.total) + " is needed with the fee, " + amount(available) + " is available, " + amount(locked) + " is still locked");
    return;
  }
  if (!m_isPersonThere && !payment.fromSites.empty()) {
    complain("Nothing was sent: the address for " + payment.fromSites[0].second + " came from a site, anybody on the way could change it, and there is nobody here to compare it. Name the address itself");
    return;
  }
  if (m_isPersonThere && (!confirm(payment) || !askPassword())) {
    std::cout << "Nothing was sent." << std::endl;
    return;
  }

  try {
    std::string hash;
    uint64_t fee = 0;
    std::string trouble;
    inWallet([&] {
      const WalletTransaction sent = m_wallet->getTransaction(m_wallet->transfer(payment.parameters));
      hash = Common::podToHex(sent.hash);
      fee = sent.fee;
      try {
        m_wallet.save();
      } catch (const std::exception& e) {
        trouble = e.what();
      }
    });
    std::cout << green << "Money successfully sent, transaction " << hash << ", fee " << amount(fee) << grey << std::endl;
    if (!trouble.empty()) {
      complain("The payment is on its way, do not repeat it. But the wallet could not be saved: " + trouble);
    }
  } catch (const std::system_error& e) {
    if (NodeRpcProxy::isAnswerLost(e.code())) {
      complain("The connection with the node broke off, and it is not known whether the payment has gone out.");
      std::cout << "Do not repeat it yet. Look at \"list 3\" in a few minutes: if it is there, it has gone." << std::endl;
      return;
    }
    complain(std::string("Nothing was sent: ") + e.what());
    if (e.code() == make_error_code(error::MIXIN_COUNT_TOO_BIG)) {
      std::cout << "There are too few coins of the same size in the chain to hide yours among " << payment.parameters.mixIn << " of them." << std::endl
        << "Write a smaller number before the address: transfer 2 <address> <amount>. With 0 everybody sees which of your coins are spent." << std::endl;
    } else if (e.code() == make_error_code(error::TRANSACTION_SIZE_TOO_BIG)) {
      std::cout << "So big a sum is made of too many small coins. The command \"optimize\" joins them for nothing, after " << parameters::MINED_MONEY_UNLOCK_WINDOW_FORK
        << " blocks the payment will go in one piece. Or send it in parts." << std::endl;
    } else if (e.code() == make_error_code(error::WRONG_AMOUNT)) {
      std::cout << "Some of the money may be in coins of less than " << amount(m_currency.defaultDustThreshold()) << ", they are spent only without anonymity: transfer 0 <address> <amount>." << std::endl;
    }
  }
}

void WalletConsole::optimize(const Arguments& args) {
  if (args.size() > 1 || (args.size() == 1 && !isNumber(args[0]))) {
    complain("use: optimize [<anonymity>]");
    return;
  }
  const uint64_t anonymity = args.empty() ? DEFAULT_ANONYMITY : std::stoul(args[0]);
  const auto before = inWallet([this] { return m_wallet->estimate(std::numeric_limits<uint64_t>::max()); });
  std::cout << "There are " << before.totalOutputCount << " coins in the wallet, " << before.fusionReadyCount << " of them may be joined"
    << (before.fusionReadyCount == 0 ? ": it takes " + std::to_string(m_currency.fusionTxMinInputCount()) + " coins of about the same size that are not locked." : std::string(".")) << std::endl;
  if (before.fusionReadyCount == 0) {
    return;
  }
  if (m_isPersonThere && (!askYesNo("Join them? It costs nothing, the money will be locked for a while.") || !askPassword())) {
    return;
  }

  size_t made = 0;
  try {
    // Some of the coins are left for a big wallet, so that not all the money is locked at once and the pool of the node is not flooded
    constexpr size_t AT_ONCE = 20;
    while (made < AT_ONCE && !m_isStopping) {
      const bool isMade = inWallet([&] { return m_wallet->createFusionTransaction(std::numeric_limits<uint64_t>::max(), anonymity) != WALLET_INVALID_TRANSACTION_ID; });
      if (!isMade) {
        break;
      }
      std::cout << "\r" << ++made << " payments to yourself" << std::flush;
    }
  } catch (const std::system_error& e) {
    std::cout << std::endl;
    complain(e.what());
    if (e.code() == make_error_code(error::MIXIN_COUNT_TOO_BIG)) {
      std::cout << "There are too few coins of the same size in the chain. Try \"optimize 0\": everybody will see that these coins have one owner, but not who that is." << std::endl;
    }
  }
  if (made > 0) {
    inWallet([this] { m_wallet.save(); });
    std::cout << std::endl << "Wait for " << parameters::MINED_MONEY_UNLOCK_WINDOW_FORK << " blocks and look with the same command if there is something to join again." << std::endl;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// WHAT HAS BEEN
// ---------------------------------------------------------------------------------------------------------------------

void WalletConsole::show(const std::vector<Transaction>& transactions, const Arguments& args) {
  size_t count = transactions.size();
  if (!args.empty()) {
    if (args.size() > 1 || !isNumber(args[0])) {
      complain("Say how many of the last ones to show, or nothing");
      return;
    }
    count = std::min<size_t>(count, std::stoul(args[0]));
  }

  const std::set<std::string> mine = myAddresses();
  int64_t came = 0;
  int64_t went = 0;
  for (size_t i = transactions.size() - count; i < transactions.size(); ++i) {
    const WalletTransaction& transaction = transactions[i].transaction;
    (transaction.totalAmount > 0 ? came : went) += transaction.totalAmount;
    std::cout << colourOf(transaction)
      << (isConfirmed(transaction) ? timeText(transaction.timestamp) : std::string("waits for a block  ")) << "  " << Common::podToHex(transaction.hash)
      << "  " << std::setw(AMOUNT_WIDTH) << signedAmount(transaction.totalAmount) << "  fee " << amount(transaction.fee);
    if (isConfirmed(transaction)) {
      std::cout << "  block " << transaction.blockHeight;
    }
    std::cout << grey << std::endl;
    if (transaction.totalAmount == 0) {
      std::cout << "    small coins joined" << std::endl;
    }
    if (const std::string id = paymentIdOf(transaction); !id.empty()) {
      std::cout << blue << "    payment ID " << id << grey << std::endl;
    }
    if (transaction.totalAmount < 0) {
      for (const WalletTransfer& transfer : transactions[i].transfers) {
        if (transfer.amount > 0 && transfer.type == WalletTransferType::USUAL && !transfer.address.empty() && mine.count(transfer.address) == 0) {
          std::cout << magenta << "    to " << transfer.address << " " << amount(transfer.amount) << grey << std::endl;
        }
      }
    }
    for (const std::string& message : transaction.messages) {
      std::cout << cyan << "    " << Common::printable(message) << grey << std::endl;
    }
  }
  std::cout << std::endl << count << " payments";
  if (came != 0) {
    std::cout << ", has come " << green << signedAmount(came) << grey;
  }
  if (went != 0) {
    std::cout << ", has gone " << maroon << signedAmount(went) << grey;
  }
  std::cout << std::endl;
}

void WalletConsole::list(const Arguments& args) {
  std::vector<Transaction> all = history();
  std::erase_if(all, [](const Transaction& item) { return item.transaction.state != WalletTransactionState::SUCCEEDED; });
  show(all, args);
}

void WalletConsole::incoming(const Arguments& args) {
  std::vector<Transaction> all = history();
  std::erase_if(all, [](const Transaction& item) { return item.transaction.state != WalletTransactionState::SUCCEEDED || item.transaction.totalAmount <= 0; });
  show(all, args);
}

void WalletConsole::outgoing(const Arguments& args) {
  std::vector<Transaction> all = history();
  std::erase_if(all, [](const Transaction& item) { return item.transaction.state != WalletTransactionState::SUCCEEDED || item.transaction.totalAmount >= 0; });
  show(all, args);
}

void WalletConsole::payments(const Arguments& args) {
  if (args.empty()) {
    complain("use: payments <payment_id> [<payment_id> ...]");
    return;
  }
  std::vector<Transaction> all = history();
  std::erase_if(all, [&](const Transaction& item) {
    return item.transaction.state != WalletTransactionState::SUCCEEDED || item.transaction.totalAmount <= 0 ||
      std::find(args.begin(), args.end(), paymentIdOf(item.transaction)) == args.end();
  });
  show(all, {});
}

void WalletConsole::comments(const Arguments& args) {
  std::vector<Transaction> all = history();
  std::erase_if(all, [](const Transaction& item) { return item.transaction.state != WalletTransactionState::SUCCEEDED || item.transaction.messages.empty(); });
  show(all, args);
}

void WalletConsole::csv(const Arguments& args) {
  const std::string path = args.empty() ? m_wallet.path() + ".csv" : args[0];
  if (m_isPersonThere && std::filesystem::exists(path) && !askYesNo(path + " is there already. Write over it?")) {
    return;
  }
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  // The mark at the beginning tells a spreadsheet that the letters are UTF-8
  file << "\xEF\xBB\xBF" << "Time,Block,Transaction,Amount,Fee,Payment ID,To,Comments\r\n";
  const std::set<std::string> mine = myAddresses();
  size_t count = 0;
  for (const Transaction& item : history()) {
    const WalletTransaction& transaction = item.transaction;
    if (transaction.state != WalletTransactionState::SUCCEEDED || transaction.totalAmount == 0) {
      continue;
    }
    std::string to;
    if (transaction.totalAmount < 0) {
      for (const WalletTransfer& transfer : item.transfers) {
        if (transfer.amount > 0 && transfer.type == WalletTransferType::USUAL && !transfer.address.empty() && mine.count(transfer.address) == 0) {
          to += (to.empty() ? "" : " ") + transfer.address;
        }
      }
    }
    std::string comments;
    for (const std::string& message : transaction.messages) {
      comments += (comments.empty() ? "" : " | ") + Common::printable(message);
    }
    file << (isConfirmed(transaction) ? timeText(transaction.timestamp) : std::string()) << ',' << (isConfirmed(transaction) ? std::to_string(transaction.blockHeight) : std::string()) << ','
      << Common::podToHex(transaction.hash) << ',' << m_currency.formatAmount(transaction.totalAmount) << ',' << amount(transaction.fee) << ',' << paymentIdOf(transaction) << ',' << to << ','
      << cell(comments) << "\r\n";
    ++count;
  }
  file.close();
  if (!file) {
    complain("Cannot write to " + path);
    return;
  }
  std::cout << count << " payments are written to " << path << std::endl;
}

void WalletConsole::contacts(const Arguments& args) {
  if (args.empty()) {
    const std::vector<WalletContact> all = inWallet([this] { return m_wallet->notes().contacts; });
    for (const WalletContact& contact : all) {
      std::cout << green << Common::printable(contact.name) << grey << "  " << contact.address << (contact.paymentId.empty() ? "" : "  payment ID " + contact.paymentId) << std::endl;
    }
    if (all.empty()) {
      std::cout << "There are none. contacts add <name> <address> [<payment_id>]" << std::endl;
    }
    return;
  }

  if (args[0] == "add" && (args.size() == 3 || args.size() == 4)) {
    AccountPublicAddress ignore;
    Crypto::Hash id;
    if (!m_currency.parseAccountAddressString(args[2], ignore)) {
      complain("This is not a Soldo address: " + args[2]);
    } else if (args.size() == 4 && !parsePaymentId(args[3], id)) {
      complain("The payment ID is wrong, it has 64 characters 0-9 and a-f");
    } else if (isNumber(args[1]) || args[1][0] == '-') {
      complain("A name cannot be a number or begin with a minus, the command transfer would not understand it");
    } else {
      inWallet([&] {
        std::vector<WalletContact>& all = m_wallet->notes().contacts;
        if (std::any_of(all.begin(), all.end(), [&](const WalletContact& known) { return known.name == args[1]; })) {
          throw std::runtime_error("There is somebody with this name already. contacts remove " + args[1]);
        }
        all.push_back({args[1], args[2], args.size() == 4 ? args[3] : std::string()});
        m_wallet.save();
      });
      std::cout << "Written down. Now you can: transfer " << args[1] << " <amount>" << std::endl;
    }
  } else if (args[0] == "remove" && args.size() == 2) {
    const size_t gone = inWallet([&] {
      const size_t result = std::erase_if(m_wallet->notes().contacts, [&](const WalletContact& known) { return known.name == args[1]; });
      if (result != 0) {
        m_wallet.save();
      }
      return result;
    });
    std::cout << (gone != 0 ? "Removed" : "There is nobody with this name") << std::endl;
  } else {
    complain("use: contacts, contacts add <name> <address> [<payment_id>], contacts remove <name>");
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// SECRETS
// ---------------------------------------------------------------------------------------------------------------------

void WalletConsole::seed(const Arguments&) {
  const auto [spend, view, account, foreign] = inWallet([this] {
    size_t others = 0;
    for (size_t i = 0; i < m_wallet->getAddressCount(); ++i) {
      others += m_wallet->getAddressNumber(i) == WALLET_FOREIGN_ADDRESS;
    }
    return std::make_tuple(m_wallet->getAddressSpendKey(0).secretKey, m_wallet->getViewKey().secretKey, m_wallet->notes().account, others);
  });
  if (spend == NULL_SECRET_KEY) {
    complain("This wallet only looks, it does not know the seed");
    return;
  }
  if (askPassword()) {
    tellSeed(spend, view);
    if (account != 0) {
      std::cout << "This is wallet number " << account << " of another seed, that seed brings it back too: --restore-seed --wallet-number " << account << std::endl;
    }
    if (foreign != 0) {
      complain("The seed does not bring back " + std::to_string(foreign) + " addresses marked with \"-\" in the command \"address\": they have keys of their own, only the file keeps them");
    }
  }
}

void WalletConsole::keys(const Arguments&) {
  if (!askPassword()) {
    return;
  }
  const auto [spend, view] = inWallet([this] { return std::make_pair(m_wallet->getAddressSpendKey(0), m_wallet->getViewKey()); });
  std::cout << std::endl;
  tellKeys(std::cout, spend, view);
}

void WalletConsole::paper(const Arguments&) {
  tellPaper(std::cout, m_currency);
}

void WalletConsole::paperToFile(const Arguments&) {
  const time_t now = std::time(nullptr);
  char name[64];
  std::strftime(name, sizeof(name), "%Y-%m-%d-%H-%M-%S-paper-wallet.txt", std::localtime(&now));
  std::ofstream file(name, std::ios::trunc);
  tellPaper(file, m_currency);
  file.close();
  if (!file) {
    complain(std::string("Cannot write to ") + name);
    return;
  }
  std::cout << "The paper wallet is in " << name << ". Print it and erase the file: whoever reads it can take the money" << std::endl;
}

void WalletConsole::password(const Arguments&) {
  if (!askPassword()) {
    return;
  }
  Tools::PasswordContainer typed;
  if (!typed.read_password(true, "New password: ") || typed.password().empty()) {
    complain("A wallet cannot be without a password, the old one stays");
    return;
  }
  const std::string fresh = typed.password();
  inWallet([&] { m_wallet.changePassword(fresh); });
  std::cout << green << "The password is changed, the wallet is saved" << grey << std::endl;
}

void WalletConsole::hardwareKey(const Arguments& args) {
  const bool isLocked = inWallet([this] { return m_wallet->hasDevice(); });
  if (args.size() != 1 || (args[0] != "on" && args[0] != "off")) {
    std::cout << (isLocked ? "The file opens only with the hardware key and the password. hardware_key off - with the password alone again"
      : "The file opens with the password. hardware_key on - with a hardware key and the password") << std::endl;
    return;
  }
  if (!askPassword()) {
    return;
  }

  if (args[0] == "off") {
    if (isLocked) {
      inWallet([this] { m_wallet.setDevice({}, {}); });
    }
    std::cout << green << "The file opens with the password alone" << grey << std::endl;
    return;
  }

  if (!HardwareKey::isPossible()) {
    complain("This computer cannot do it, Windows 11 22H2 or newer is needed");
    return;
  }
  const bool hasSeed = inWallet([this] { return !seedOf(m_wallet->getAddressSpendKey(0).secretKey, m_wallet->getViewKey().secretKey).empty(); });
  std::cout << "If the key is lost or broken, the file cannot be opened any more, by anybody. " << (hasSeed ? "Then only the 25 words bring the money back" : "Then only the private keys bring the money back")
    << (isLocked ? "." : ", see the commands \"seed\" and \"keys\".") << std::endl
    << "A Trezor can be replaced by another one with the same recovery words, other keys have no copy." << std::endl;
  if (!askYesNo("Are they written down on paper?")) {
    std::cout << "Do it first." << std::endl;
    return;
  }
  std::cout << "Windows will ask for the key twice: to make a record and to try it. Follow its window and the screen of the key." << std::endl;
  const std::string record = HardwareKey::make(inWallet([this] { return m_wallet->getAddress(0).substr(0, 9); }));
  const Crypto::Hash secret = HardwareKey::secretOf(record);
  inWallet([&] { m_wallet.setDevice(record, secret); });
  std::cout << green << "The file opens only with this key and the password now" << grey << std::endl
    << "Older copies of the file still open with the password alone: erase them if somebody may get to them." << std::endl;
}

// ---------------------------------------------------------------------------------------------------------------------
// THE NODE AND THE REST
// ---------------------------------------------------------------------------------------------------------------------

std::string WalletConsole::askSite(const std::string& name) {
  std::string host = name.starts_with("http://") ? name.substr(7) : name;
  const size_t slash = host.find('/');
  const std::string path = slash == std::string::npos ? "/" : host.substr(slash);
  host = host.substr(0, slash);

  HttpClient client(m_dispatcher, host, 80);
  HttpRequest request;
  HttpResponse response;
  request.setUrl(path);
  client.request(request, response);
  if (response.getStatus() != HttpResponse::STATUS_200) {
    throw std::runtime_error("The site " + host + " did not say the address, its answer is " + std::to_string(response.getStatus()));
  }
  std::string address;
  try {
    address = Common::JsonValue::fromString(response.getBody())("digitalname1")[0](CRYPTONOTE_ASSET_TICKER).getString();
  } catch (const std::exception&) {
    throw std::runtime_error("The answer of the site " + host + " cannot be understood");
  }
  AccountPublicAddress ignore;
  if (!m_currency.parseAccountAddressString(address, ignore)) {
    throw std::runtime_error("What the site " + host + " has answered is not a Soldo address");
  }
  return address;
}

void WalletConsole::height(const Arguments&) {
  const auto [wallet, local, known] = inWallet([this] { return std::make_tuple(m_wallet->getBlockCount(), m_wallet.node().getLocalBlockCount(), m_wallet.node().getKnownBlockCount()); });
  std::cout << "The wallet has read " << wallet << " blocks, the node has " << local << ", there are " << std::max(local, known) << " in the network" << std::endl;
  if (local == 0) {
    complain("The node does not answer");
  } else if (local < known) {
    std::cout << "The node is still getting blocks, the balance is not complete." << std::endl;
  } else if (wallet < local) {
    std::cout << "The wallet is still reading, the balance is not complete." << std::endl;
  }
}

void WalletConsole::lastBlock(const Arguments&) {
  std::cout << inWallet([this] { return m_wallet.node().getLastLocalBlockHeight(); }) << std::endl;
}

void WalletConsole::reset(const Arguments&) {
  inWallet([this] { m_wallet->rescan(); });
  waitForChain();
  inWallet([this] { m_wallet.save(); });
  balance({});
}

void WalletConsole::saveNow(const Arguments&) {
  inWallet([this] { m_wallet.save(); });
  std::cout << "The wallet is saved" << std::endl;
}

void WalletConsole::startMining(const Arguments& args) {
  if (args.size() > 1 || (args.size() == 1 && (!isNumber(args[0]) || std::stoul(args[0]) < 1 || std::stoul(args[0]) > 1024))) {
    complain("use: start_mining [<threads>]");
    return;
  }
  inWallet([&] {
    COMMAND_RPC_START_MINING::request request;
    COMMAND_RPC_START_MINING::response response;
    request.miner_address = m_wallet->getAddress(0);
    request.threads_count = args.empty() ? 1 : std::stoul(args[0]);
    HttpClient client(m_dispatcher, m_settings.nodeHost, m_settings.nodePort);
    invokeJsonCommand(client, "/start_mining", request, response);
    std::cout << (response.status == CORE_RPC_STATUS_OK ? "The node mines to this wallet" : "The node does not mine: " + response.status) << std::endl;
  });
}

void WalletConsole::stopMining(const Arguments&) {
  inWallet([&] {
    COMMAND_RPC_STOP_MINING::request request;
    COMMAND_RPC_STOP_MINING::response response;
    HttpClient client(m_dispatcher, m_settings.nodeHost, m_settings.nodePort);
    invokeJsonCommand(client, "/stop_mining", request, response);
    std::cout << (response.status == CORE_RPC_STATUS_OK ? "The node does not mine any more" : "The node says: " + response.status) << std::endl;
  });
}

void WalletConsole::silent(const Arguments&) {
  m_settings.isSilent = !m_settings.isSilent;
  std::cout << (m_settings.isSilent ? "New payments will not be shown" : "New payments will be shown") << std::endl;
}

void WalletConsole::logLevel(const Arguments& args) {
  if (args.size() != 1 || !isNumber(args[0]) || std::stoul(args[0]) > Logging::TRACE) {
    complain("use: log <0-4>");
    return;
  }
  m_log.setMaxLevel(static_cast<Logging::Level>(std::stoul(args[0])));
}

void WalletConsole::help(const Arguments&) { showCommands(); }

void WalletConsole::showCommands() {
  Common::ConsoleHandler console;
  for (const Command& command : commands()) {
    console.setHandler(command.name, nullptr, command.help);
  }
  std::cout << console.getUsage();
}

void WalletConsole::exit(const Arguments&) {
  // It may have come from the command line, before the console has started
  m_isStopping = true;
  m_console.requestStop();
}
