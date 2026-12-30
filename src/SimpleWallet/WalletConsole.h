#pragma once

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Common/ConsoleHandler.h"
#include "CryptoNoteCore/Currency.h"
#include "Logging/LoggerManager.h"
#include "System/Dispatcher.h"
#include "System/Event.h"
#include "Wallet/OpenWallet.h"

// The wallet as a person sees it: a line to type commands in and what they answer.
//
// The wallet itself lives in the thread of the dispatcher, the commands come from the thread of the console. A command does its talking there
// and goes over to the wallet for a moment, see inWallet.
class WalletConsole {
public:
  struct Settings {
    // It was in the command line, so there is no sense in asking for it again
    bool isPasswordGiven = false;
    bool isSilent = false;
    std::string nodeHost;
    uint16_t nodePort = 0;
    // To do at once, as if it was typed
    std::vector<std::string> command;
  };

  WalletConsole(System::Dispatcher& dispatcher, const CryptoNote::Currency& currency, Logging::LoggerManager& log, CryptoNote::OpenWallet& wallet, Settings settings);

  // Until the person leaves. The wallet has to be open, and it stays open.
  void run();
  // From any thread
  void stop();
  static void showCommands();

private:
  using Arguments = std::vector<std::string>;
  using Transaction = CryptoNote::WalletTransactionWithTransfers;
  struct Payment;

  void waitForChain();
  struct Command;
  static const std::vector<Command>& commands();
  void tell(const CryptoNote::WalletTransaction& transaction);

  // Does something with the wallet and waits for it. Nothing else touches the wallet meanwhile.
  template <typename Action>
  auto inWallet(Action action) -> decltype(action());
  bool askPassword();
  std::string amount(uint64_t sum) const { return m_currency.formatAmount(sum); }
  using Colour = std::ostream& (*)(std::ostream&);
  Colour colourOf(const CryptoNote::WalletTransaction& transaction) const;
  std::string signedAmount(int64_t sum) const;
  std::vector<Transaction> history();
  std::set<std::string> myAddresses();

  void address(const Arguments& args);
  void balance(const Arguments& args);
  void transfer(const Arguments& args);
  void optimize(const Arguments& args);
  void list(const Arguments& args);
  void incoming(const Arguments& args);
  void outgoing(const Arguments& args);
  void payments(const Arguments& args);
  void comments(const Arguments& args);
  void csv(const Arguments& args);
  void contacts(const Arguments& args);
  void seed(const Arguments& args);
  void keys(const Arguments& args);
  void paper(const Arguments& args);
  void paperToFile(const Arguments& args);
  void height(const Arguments& args);
  void lastBlock(const Arguments& args);
  void reset(const Arguments& args);
  void saveNow(const Arguments& args);
  void password(const Arguments& args);
  void hardwareKey(const Arguments& args);
  void startMining(const Arguments& args);
  void stopMining(const Arguments& args);
  void silent(const Arguments& args);
  void logLevel(const Arguments& args);
  void help(const Arguments& args);
  void exit(const Arguments& args);

  void show(const std::vector<Transaction>& transactions, const Arguments& args);
  bool parse(const Arguments& args, Payment& payment);
  bool confirm(const Payment& payment);
  std::string askSite(const std::string& name);

  System::Dispatcher& m_dispatcher;
  const CryptoNote::Currency& m_currency;
  Logging::LoggerManager& m_log;
  Settings m_settings;
  CryptoNote::OpenWallet& m_wallet;
  Common::ConsoleHandler m_console;

  System::Event m_stop;
  std::atomic<bool> m_isStopping = false;
  // Somebody can answer a question. A script cannot: it has given the command and the password, and nothing more is to be expected of it
  bool m_isPersonThere = true;
  std::atomic<bool> m_isChainRead = false;
  std::atomic<bool> m_isTalking = false;
};
