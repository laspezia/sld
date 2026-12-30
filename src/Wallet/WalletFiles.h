#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "CryptoNote.h"
#include "Wallet/WalletGreen.h"

// Files with wallets: which one is meant, how it is made, how it is replaced without a moment when there is none.
namespace CryptoNote {

// "money" means money.wallet, as it always did. A file without the ending is taken as it is if it is there.
std::string walletFileName(const std::string& typed);

// What a wallet is made of
struct NewWallet {
  // NULL_SECRET_KEY: the wallet will only look
  Crypto::SecretKey spendSecretKey{};
  // Without a spend key
  Crypto::PublicKey spendPublicKey{};
  Crypto::SecretKey viewSecretKey{};
  // It has just been invented, so there is nothing to look for in the chain
  bool isFresh = false;
  WalletNotes notes;
  // The addresses of the row that were in use, see WalletGreen::restoreAddresses
  uint32_t addresses = 1;
};

// Throws if there is such a file already. Needs no node.
void createWalletFile(const Currency& currency, System::Dispatcher& dispatcher, const std::string& path, const std::string& password, const NewWallet& wallet);

// A file of build 782 and earlier can be opened by old programs, and after the first saving it cannot. So it is copied aside first.
// Returns the name of the copy, or nothing if there was no need.
std::optional<std::string> keepOldFile(const WalletGreen& wallet, const std::string& path);

// The new file is written next to the old one and takes its place when it is complete
void saveWalletFile(IWallet& wallet, const std::string& path);

// The keys of the first wallets of 2014-2016 lay apart from the rest, in a file .keys
AccountKeys readKeysFile(const std::string& path, const std::string& password);

}
