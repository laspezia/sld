#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "IWallet.h"

// What lay in the files of sldw before build 787 (versions 1 and 2): one address and its history. They are only read, see WalletSerialization.cpp.
namespace CryptoNote {

class ISerializer;

struct OldWalletKeys {
  uint64_t creationTimestamp = 0;
  Crypto::PublicKey spendPublicKey{};
  Crypto::SecretKey spendSecretKey{};
  Crypto::PublicKey viewPublicKey{};
  Crypto::SecretKey viewSecretKey{};

  void serialize(ISerializer& s);
};

struct OldWalletTransaction {
  uint64_t firstTransfer = 0;
  uint64_t transferCount = 0;
  WalletTransaction transaction{};

  void serialize(ISerializer& s);
};

struct OldWalletTransfer {
  std::string address;
  int64_t amount = 0;

  void serialize(ISerializer& s);
};

// "No transfers" in firstTransfer
constexpr uint64_t OLD_WALLET_NO_TRANSFER = std::numeric_limits<uint64_t>::max();

}
