#pragma once

#include <cstdint>

#include "CryptoNote.h"

// How many wallets and many addresses are made from one secret. None of this may ever change: money lies on these keys.
namespace CryptoNote {

// Wallet number 0 is the key of the seed itself, as it has always been. The others cannot be connected with it or with each other by anybody
// who has not got the seed, and one of them does not open the others.
Crypto::SecretKey walletKeyOfSeed(const Crypto::SecretKey& seedKey, uint32_t number);

// The view key of a wallet that has a seed
KeyPair viewKeyOf(const Crypto::SecretKey& spendSecretKey);

// Address number 0 is the wallet itself. All the addresses have its view key, so one look at the chain finds the payments to all of them. It is
// the second half of the address too: whoever sees two addresses sees that they are of one wallet.
// The public key alone is enough to make addresses: a shop can do it without the key that spends.
// The secret key of any of them together with the view key opens the whole wallet, do not give it to anybody.
Crypto::PublicKey addressPublicKey(const Crypto::PublicKey& spendPublicKey, const Crypto::SecretKey& viewSecretKey, uint32_t number);
Crypto::SecretKey addressSecretKey(const Crypto::SecretKey& spendSecretKey, const Crypto::SecretKey& viewSecretKey, uint32_t number);

}
