#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "Common/OnlyOne.h"
#include "CryptoNoteCore/Currency.h"
#include "INode.h"
#include "System/ContextGroup.h"
#include "System/Dispatcher.h"
#include "System/Event.h"
#include "Wallet/WalletGreen.h"

namespace CryptoNote {

// A wallet at work: its file, the node that tells it about the chain, the saving in time. Whoever talks to the outer world, a person in the
// console or a program by JSON-RPC, stands above it. Everything here belongs to the thread of the dispatcher.
class OpenWallet {
public:
  OpenWallet(System::Dispatcher& dispatcher, const Currency& currency, INode& node);
  // Without saving
  ~OpenWallet();
  OpenWallet(const OpenWallet&) = delete;
  OpenWallet& operator=(const OpenWallet&) = delete;

  // Throws WRONG_PASSWORD and may be called again then
  void open(const std::string& path, const std::string& password);
  // Saves and closes. If it could not be saved, it throws and is closed all the same.
  void close();

  void save();
  void changePassword(const std::string& fresh);
  // See WalletGreen::setDevice. Saves at once
  void setDevice(const std::string& record, const Crypto::Hash& secret);

  WalletGreen& operator*() { return *m_wallet; }
  WalletGreen* operator->() { return m_wallet.get(); }
  INode& node() { return m_node; }
  const std::string& path() const { return m_path; }
  const std::string& password() const { return m_password; }
  // The name of the copy that was made because the file was of an old program
  const std::optional<std::string>& keptCopy() const { return m_keptCopy; }

  // Set while nobody works with the wallet. A payment asks the node on its way, another one must not begin meanwhile
  System::Event& free() { return m_free; }

  // Has to be here before open, if the file may be locked with a hardware key
  AskDevice askDevice;
  // A payment has been seen, or something about it has changed
  std::function<void(const WalletTransaction&)> onTransaction;
  // The wallet is saved from time to time by itself, and nobody waits for the result
  std::function<void(const std::string&)> onSavingFailed;

private:
  void listen();
  void saveFromTimeToTime();
  void stopWorkers();

  System::Dispatcher& m_dispatcher;
  const Currency& m_currency;
  INode& m_node;
  std::unique_ptr<WalletGreen> m_wallet;
  System::Event m_free;
  std::unique_ptr<System::ContextGroup> m_workers;
  std::string m_path;
  std::string m_password;
  std::optional<std::string> m_keptCopy;
  Common::OnlyOne m_guard;
  bool m_isChanged = false;
};

}
