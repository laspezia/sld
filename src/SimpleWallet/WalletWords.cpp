#include "WalletWords.h"

#include <iostream>

#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteBasic.h"
#include "Wallet/WalletKeys.h"
#include "crypto/crypto.h"
#include "mnemonics/Phrase.h"
#include "zrainbow.h"

using namespace CryptoNote;

bool askYesNo(const std::string& question) {
  for (;;) {
    std::cout << question << " (y/n): " << std::flush;
    std::string answer;
    if (!std::getline(std::cin, answer)) {
      std::cout << std::endl;
      return false;
    }
    Common::trim(answer);
    if (answer == "y" || answer == "Y" || answer == "yes") {
      return true;
    }
    if (answer == "n" || answer == "N" || answer == "no") {
      return false;
    }
  }
}

std::string seedOf(const Crypto::SecretKey& spend, const Crypto::SecretKey& view) {
  return spend != NULL_SECRET_KEY && viewKeyOf(spend).secretKey == view ? Phrase::fromKey(spend) : std::string();
}

void tellSeed(const Crypto::SecretKey& spend, const Crypto::SecretKey& view) {
  const std::string words = seedOf(spend, view);
  if (words.empty()) {
    std::cout << std::endl << red << "This wallet has no seed." << std::endl
      << teal << "Write down its two private keys, the command \"keys\" shows them: without them the money is lost together with the file." << grey << std::endl;
    return;
  }
  std::cout << std::endl << yellow << "THE SEED OF THIS WALLET, 25 WORDS:" << std::endl << std::endl
    << maroon << words << std::endl << std::endl
    << teal << "Write them down on paper now. They bring the money back when the file or the password is lost." << std::endl
    << "Whoever reads them can take the money. The command \"seed\" shows them again." << grey << std::endl;
}

void tellKeys(std::ostream& out, const KeyPair& spend, const KeyPair& view) {
  if (spend.secretKey != NULL_SECRET_KEY) {
    out << Common::podToHex(spend.secretKey) << " - PRIVATE spend key: whoever has it can take the money" << std::endl;
  }
  out << Common::podToHex(view.secretKey) << " - PRIVATE view key: whoever has it sees what comes in" << std::endl
    << Common::podToHex(spend.publicKey) << " - PUBLIC spend key" << std::endl
    << Common::podToHex(view.publicKey) << " - PUBLIC view key" << std::endl;
}

void tellPaper(std::ostream& out, const Currency& currency) {
  KeyPair spend;
  Crypto::generate_keys(spend.publicKey, spend.secretKey);
  const KeyPair view = viewKeyOf(spend.secretKey);
  out << std::endl << "Paper wallet ADDRESS is:" << std::endl << std::endl << currency.accountAddressAsString({spend.publicKey, view.publicKey}) << std::endl
    << std::endl << "Paper wallet SEED is:" << std::endl << std::endl << Phrase::fromKey(spend.secretKey) << std::endl
    << std::endl << "Paper wallet KEYS are:" << std::endl << std::endl;
  tellKeys(out, spend, view);
}
