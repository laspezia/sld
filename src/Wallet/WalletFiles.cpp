#include "WalletFiles.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "Common/StringTools.h"
#include "CryptoNoteCore/Account.h"
#include "CryptoNoteCore/CryptoNoteBasic.h"
#include "CryptoNoteCore/CryptoNoteSerialization.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "NodeStub.h"
#include "Serialization/SerializationTools.h"
#include "Wallet/WalletErrors.h"
#include "crypto/chacha.h"
#include "crypto/crypto.h"

namespace CryptoNote {

namespace {

constexpr uint32_t PRESENT_VERSION = 6;

bool exists(const std::string& path) {
  std::error_code ignore;
  return std::filesystem::is_regular_file(path, ignore);
}

struct KeysFile {
  Crypto::chacha_iv iv;
  std::string data;

  void serialize(ISerializer& s) {
    s(iv, "iv");
    s(data, "account_data");
  }
};

bool isPair(const Crypto::SecretKey& secret, const Crypto::PublicKey& expected) {
  Crypto::PublicKey made;
  return Crypto::secret_key_to_public_key(secret, made) && made == expected;
}

}

std::string walletFileName(const std::string& typed) {
  if (typed.ends_with(".wallet") || typed.ends_with(".keys") || exists(typed)) {
    return typed;
  }
  return typed + ".wallet";
}

void saveWalletFile(IWallet& wallet, const std::string& path) {
  const std::string fresh = path + ".new";
  try {
    std::ofstream file(fresh, std::ios::binary | std::ios::trunc);
    if (!file) {
      throw std::runtime_error("cannot write to " + fresh);
    }
    wallet.save_711WG(file, true, true);
    // A full disk shows up only here
    file.close();
    if (!file) {
      throw std::runtime_error("cannot write to " + fresh + ", the disk may be full");
    }
    std::filesystem::rename(fresh, path);
  } catch (...) {
    std::error_code ignore;
    std::filesystem::remove(fresh, ignore);
    throw;
  }
}

std::optional<std::string> keepOldFile(const WalletGreen& wallet, const std::string& path) {
  if (wallet.loadedVersion() == 0 || wallet.loadedVersion() >= PRESENT_VERSION) {
    return std::nullopt;
  }
  std::string copy = path + ".before-787";
  for (int i = 2; exists(copy); ++i) {
    copy = path + ".before-787-" + std::to_string(i);
  }
  std::filesystem::copy_file(path, copy);
  return copy;
}

void createWalletFile(const Currency& currency, System::Dispatcher& dispatcher, const std::string& path, const std::string& password, const NewWallet& made) {
  if (std::filesystem::exists(path)) {
    throw std::runtime_error(path + " already exists");
  }
  NodeStub nobody;
  WalletGreen wallet(dispatcher, currency, nobody);
  wallet.initializeWithViewKey(made.viewSecretKey, password);
  if (made.spendSecretKey == NULL_SECRET_KEY) {
    wallet.createAddress_WG(made.spendPublicKey);
  } else {
    wallet.createAddress_WG(made.spendSecretKey, !made.isFresh);
  }
  wallet.notes() = made.notes;
  if (made.addresses > 1) {
    wallet.restoreAddresses(made.addresses);
  }

  std::ofstream file(path, std::ios::binary);
  wallet.save_711WG(file, true, false);
  file.close();
  wallet.shutdown();
  if (!file) {
    std::error_code ignore;
    std::filesystem::remove(path, ignore);
    throw std::runtime_error("cannot write to " + path);
  }
}

AccountKeys readKeysFile(const std::string& path, const std::string& password) {
  std::string content;
  KeysFile file;
  if (!Common::loadFileToString(path, content) || !fromBinaryArray(file, Common::asBinaryArray(content))) {
    throw std::runtime_error("cannot read " + path);
  }

  Crypto::chacha_key key;
  Crypto::cn_context context;
  Crypto::generate_chacha8_key(context, password, key);
  std::string plain(file.data.size(), '\0');
  Crypto::chacha8(file.data.data(), file.data.size(), key, file.iv, plain.data());

  AccountBase account;
  const AccountKeys& keys = account.getAccountKeys();
  if (!loadFromBinaryKeyValue(account, plain) || !isPair(keys.viewSecretKey, keys.address.viewPublicKey) || !isPair(keys.spendSecretKey, keys.address.spendPublicKey)) {
    throw std::system_error(make_error_code(error::WRONG_PASSWORD));
  }
  return keys;
}

}
