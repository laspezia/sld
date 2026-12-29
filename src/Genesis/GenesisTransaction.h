// The only transaction of the first block. It is made once in the life of a coin, so the daemon knows nothing about it.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>

#include "CryptoNoteCore/CryptoNoteBasic.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/TransactionExtra.h"
#include "CryptoNoteConfig.h"
#include "crypto/crypto.h"

namespace CryptoNote {

struct Premine {
  AccountPublicAddress address;
  uint64_t amount;
};

// Without a premine there are no outputs: the first block of Soldo is like that, its coins came with the next one
inline Transaction makeGenesisTransaction(const std::optional<Premine>& premine) {
  Transaction tx;
  tx.version = TRANSACTION_VERSION_1;
  tx.unlockTime = 1;
  tx.inputs.push_back(BaseInput{0});
  const KeyPair key = generateKeyPair();
  addTransactionPublicKeyToExtra(tx.extra, key.publicKey);
  if (premine) {
    Crypto::KeyDerivation derivation;
    KeyOutput output;
    if (!Crypto::generate_key_derivation(premine->address.viewPublicKey, key.secretKey, derivation) ||
        !Crypto::derive_public_key(derivation, 0, premine->address.spendPublicKey, output.key)) {
      throw std::runtime_error("the address has a wrong key");
    }
    tx.outputs.push_back({premine->amount, output});
  }
  return tx;
}

}
