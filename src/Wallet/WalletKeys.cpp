#include "WalletKeys.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>

#include "crypto/crypto.h"
#include "crypto/crypto-ops.h"
#include "crypto/hash.h"

namespace CryptoNote {

namespace {

// The name keeps this apart from every other use of the same secret
Crypto::Hash named(std::string_view name, const Crypto::SecretKey& secret, uint32_t number) {
  std::string data(name);
  data.append(reinterpret_cast<const char*>(secret.data), sizeof(secret.data));
  for (int shift = 0; shift < 32; shift += 8) {
    data.push_back(static_cast<char>(number >> shift));
  }
  return Crypto::cn_fast_hash(data.data(), data.size());
}

Crypto::KeyDerivation addressesOf(const Crypto::SecretKey& viewSecretKey) {
  const Crypto::Hash hash = named("Soldo addresses", viewSecretKey, 0);
  Crypto::KeyDerivation result;
  static_assert(sizeof(result) == sizeof(hash));
  std::memcpy(&result, &hash, sizeof(result));
  return result;
}

}

Crypto::SecretKey walletKeyOfSeed(const Crypto::SecretKey& seedKey, uint32_t number) {
  if (number == 0) {
    return seedKey;
  }
  const Crypto::Hash hash = named("Soldo wallet", seedKey, number);
  Crypto::SecretKey result;
  std::memcpy(&result, &hash, sizeof(result));
  sc_reduce32(reinterpret_cast<unsigned char*>(&result));
  return result;
}

KeyPair viewKeyOf(const Crypto::SecretKey& spendSecretKey) {
  const Crypto::Hash hash = Crypto::cn_fast_hash(&spendSecretKey, sizeof(spendSecretKey));
  Crypto::SecretKey seed;
  std::memcpy(&seed, &hash, sizeof(seed));
  KeyPair result;
  Crypto::generate_keys_from_seed(result.publicKey, result.secretKey, seed);
  return result;
}

Crypto::PublicKey addressPublicKey(const Crypto::PublicKey& spendPublicKey, const Crypto::SecretKey& viewSecretKey, uint32_t number) {
  if (number == 0) {
    return spendPublicKey;
  }
  Crypto::PublicKey result;
  if (!Crypto::derive_public_key(addressesOf(viewSecretKey), number, spendPublicKey, result)) {
    throw std::runtime_error("The public key of the wallet is wrong");
  }
  return result;
}

Crypto::SecretKey addressSecretKey(const Crypto::SecretKey& spendSecretKey, const Crypto::SecretKey& viewSecretKey, uint32_t number) {
  if (number == 0) {
    return spendSecretKey;
  }
  if (!Crypto::check_skey(spendSecretKey)) {
    throw std::runtime_error("The secret key of the wallet is wrong");
  }
  Crypto::SecretKey result;
  Crypto::derive_secret_key(addressesOf(viewSecretKey), number, spendSecretKey, result);
  return result;
}

}
