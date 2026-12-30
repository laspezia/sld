#include "WalletMaker.h"

#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "Common/Base58.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteBasicImpl.h"
#include "PasswordContainer.h"
#include "Wallet/WalletFiles.h"
#include "Wallet/WalletKeys.h"
#include "WalletWords.h"
#include "crypto/crypto.h"
#include "mnemonics/Phrase.h"
#include "zrainbow.h"

using namespace CryptoNote;

namespace {

// Asks for what was not given in the command line
std::string need(const std::string& given, const std::string& question) {
  std::string value = given;
  if (value.empty()) {
    std::cout << teal << question << grey << std::endl;
    std::getline(std::cin, value);
  }
  Common::trim(value);
  if (value.empty()) {
    throw std::runtime_error("nothing was typed in");
  }
  return value;
}

Crypto::SecretKey secretKey(const std::string& text, const std::string& name) {
  Crypto::SecretKey key;
  if (!Common::podFromHex(text, key) || !Crypto::check_skey(key) || key == NULL_SECRET_KEY) {
    throw std::runtime_error("this is not a " + name + ", it has 64 characters 0-9 and a-f");
  }
  return key;
}

NewWallet askForWallet(const Arguments& arguments, char kind, const Currency& currency) {
  NewWallet wallet;
  wallet.addresses = arguments.addresses;
  if (wallet.addresses < 1 || wallet.addresses > 100000) {
    throw std::runtime_error("--addresses is from 1 to 100000");
  }
  switch (kind) {
  case 'g': {
    KeyPair spend;
    Crypto::generate_keys(spend.publicKey, spend.secretKey);
    wallet.spendSecretKey = spend.secretKey;
    wallet.viewSecretKey = viewKeyOf(spend.secretKey).secretKey;
    wallet.isFresh = true;
    wallet.addresses = 1;
    break;
  }
  case 's': {
    const Phrase::Reading seed = Phrase::toKey(need(arguments.seed, "Type the words of the seed:"));
    if (seed.isOld) {
      std::cout << khaki << "This is a seed of 24 words, there is nothing in it to notice a wrong word by." << std::endl
        << "Look at the address of the wallet: if it is not yours, one of the words is wrong." << grey << std::endl;
    }
    wallet.notes.account = arguments.walletNumber;
    wallet.spendSecretKey = walletKeyOfSeed(seed.key, wallet.notes.account);
    wallet.viewSecretKey = viewKeyOf(wallet.spendSecretKey).secretKey;
    break;
  }
  case 'k':
    wallet.spendSecretKey = secretKey(need(arguments.spendKey, "Type the private spend key:"), "private spend key");
    wallet.viewSecretKey = secretKey(need(arguments.viewKey, "Type the private view key:"), "private view key");
    break;
  case 'l': {
    uint64_t prefix;
    std::string data;
    AccountKeys keys;
    if (!Tools::Base58::decode_addr(need(arguments.legacyKey, "Type the long private key:"), prefix, data) || prefix != currency.publicAddressBase58Prefix() || data.size() != sizeof(keys)) {
      throw std::runtime_error("this is not a private key of the window wallet");
    }
    std::memcpy(&keys, data.data(), sizeof(keys));
    wallet.spendSecretKey = keys.spendSecretKey;
    wallet.viewSecretKey = keys.viewSecretKey;
    if (!Crypto::check_skey(wallet.spendSecretKey) || !Crypto::check_skey(wallet.viewSecretKey)) {
      throw std::runtime_error("this private key is damaged");
    }
    break;
  }
  case 'r': {
    AccountPublicAddress address;
    if (!currency.parseAccountAddressString(need(arguments.address, "Type the address of the wallet:"), address)) {
      throw std::runtime_error("this is not a Soldo address");
    }
    wallet.viewSecretKey = secretKey(need(arguments.viewKey, "Type its private view key:"), "private view key");
    Crypto::PublicKey made;
    if (!Crypto::secret_key_to_public_key(wallet.viewSecretKey, made) || made != address.viewPublicKey) {
      throw std::runtime_error("this is not the private view key of this address");
    }
    wallet.spendPublicKey = address.spendPublicKey;
    break;
  }
  default:
    throw std::logic_error("no such kind of a wallet");
  }
  return wallet;
}

void writeKeysBackup(const std::string& path, const ChosenWallet& chosen, const NewWallet& wallet) {
  KeyPair spend{wallet.spendPublicKey, wallet.spendSecretKey};
  if (spend.secretKey != NULL_SECRET_KEY) {
    Crypto::secret_key_to_public_key(spend.secretKey, spend.publicKey);
  }
  KeyPair view{{}, wallet.viewSecretKey};
  Crypto::secret_key_to_public_key(view.secretKey, view.publicKey);
  std::ofstream file(path, std::ios::trunc);
  file << "WHOEVER READS THIS CAN TAKE THE MONEY. Print it, put it on a stick, and erase it from the computer." << std::endl << std::endl
    << chosen.path << " - the file of the wallet" << std::endl << chosen.password << " - its password" << std::endl << std::endl;
  const std::string words = seedOf(spend.secretKey, view.secretKey);
  file << (words.empty() ? std::string("The wallet has no seed, only the keys.") : "The seed: " + words) << std::endl << std::endl;
  tellKeys(file, spend, view);
  file.close();
  if (!file) {
    throw std::runtime_error("the wallet is made, but the keys could not be written to " + path);
  }
}

// What to do is asked if it was not said. 0: the person wants to leave.
char askForAction(const Arguments& arguments) {
  if (arguments.kind != 0) {
    return arguments.kind;
  }
  if (!arguments.newFile.empty()) {
    return 'g';
  }
  if (!arguments.openFile.empty()) {
    return 'o';
  }

  std::cout << std::endl << teal << "What do you want to do?" << std::endl << std::endl
    << yellow << "O" << teal << "pen a wallet" << std::endl
    << yellow << "G" << teal << "enerate a new wallet" << std::endl
    << "Bring a wallet back by its " << yellow << "S" << teal << "eed" << std::endl
    << "Bring a wallet back by its two private " << yellow << "K" << teal << "eys" << std::endl
    << "Bring a wallet back by the " << yellow << "L" << teal << "ong key of the old window wallet" << std::endl
    << "Make a " << yellow << "R" << teal << "ead-only wallet by the address and the view key" << std::endl
    << yellow << "E" << teal << "xit" << grey << std::endl << std::endl;
  std::string answer;
  while (std::getline(std::cin, answer)) {
    const char letter = answer.empty() ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(answer[0])));
    if (letter == 'e') {
      return 0;
    }
    if (std::string("ogsklr").find(letter) != std::string::npos) {
      return letter;
    }
    std::cout << "Type one of the letters: O, G, S, K, L, R, E" << std::endl;
  }
  return 0;
}

std::string askForPath(const std::string& given) {
  std::string typed = given;
  while (typed.empty()) {
    std::cout << "The name of the file: " << std::flush;
    if (!std::getline(std::cin, typed)) {
      throw std::runtime_error("the name of the file was not given");
    }
    Common::trim(typed);
  }
  return walletFileName(typed);
}

}

bool chooseWallet(const Arguments& arguments, const Currency& currency, System::Dispatcher& dispatcher, ChosenWallet& chosen) {
  const char action = askForAction(arguments);
  if (action == 0) {
    return false;
  }
  const bool isNew = action != 'o';
  chosen.path = askForPath(isNew ? arguments.newFile : arguments.openFile);
  const std::string backup = chosen.path + ".backup.txt";
  if (isNew) {
    for (const std::string& path : {chosen.path, arguments.isBackupWanted ? backup : chosen.path}) {
      if (std::filesystem::exists(path)) {
        throw std::runtime_error(path + " already exists");
      }
    }
  } else if (!std::filesystem::exists(chosen.path)) {
    throw std::runtime_error("there is no file " + chosen.path);
  }

  chosen.password = arguments.password;
  chosen.isPasswordGiven = arguments.isPasswordGiven;
  if (!chosen.isPasswordGiven) {
    // A slip in the password of a new file would lock it for ever
    Tools::PasswordContainer typed;
    if (!(isNew ? typed.read_password(true, "Make up a password for the wallet: ") : typed.read_password(false, "Password: ")) || (isNew && typed.password().empty())) {
      throw std::runtime_error("the password was not given");
    }
    chosen.password = typed.password();
  }

  if (isNew) {
    const NewWallet wallet = askForWallet(arguments, action, currency);
    createWalletFile(currency, dispatcher, chosen.path, chosen.password, wallet);
    std::cout << green << "The wallet is made: " << chosen.path << grey << std::endl;
    if (wallet.spendSecretKey != NULL_SECRET_KEY) {
      tellSeed(wallet.spendSecretKey, wallet.viewSecretKey);
    }
    if (arguments.isBackupWanted) {
      writeKeysBackup(backup, chosen, wallet);
      std::cout << khaki << "The keys and the password are in " << backup << ", anybody can read it" << grey << std::endl;
    }
  } else if (chosen.path.ends_with(".keys")) {
    const std::string path = chosen.path.substr(0, chosen.path.size() - 5) + ".wallet";
    const AccountKeys keys = readKeysFile(chosen.path, chosen.password);
    NewWallet wallet;
    wallet.spendSecretKey = keys.spendSecretKey;
    wallet.viewSecretKey = keys.viewSecretKey;
    createWalletFile(currency, dispatcher, path, chosen.password, wallet);
    std::cout << "A wallet is made of the old file of keys: " << path << ". The old file stays as it is" << std::endl;
    chosen.path = path;
  }
  return true;
}
