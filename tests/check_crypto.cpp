// The curve must give the same answers bit for bit for ever: every signature and every key of the chain rests on it.
// The digests below were taken from the code the network has been running since 2014.
#include "check.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "Common/StringTools.h"
#include "crypto/crypto.h"
#include "crypto/hash.h"

extern "C" {
#include "crypto/crypto-ops.h"
}

using namespace Crypto;

namespace {

struct Bytes { unsigned char data[32]; };

// The same numbers on every machine: a hash of a counter
class Numbers {
public:
  explicit Numbers(uint64_t seed) : m_state{seed, 0} {}

  Bytes any() {
    ++m_state[1];
    const Hash hash = cn_fast_hash(m_state, sizeof m_state);
    Bytes bytes;
    std::memcpy(bytes.data, hash.data, sizeof bytes.data);
    return bytes;
  }

  Bytes scalar() {
    Bytes bytes = any();
    sc_reduce32(bytes.data);
    return bytes;
  }

  ge_p3 point() {
    ge_p3 point;
    ge_scalarmult_base(&point, scalar().data);
    return point;
  }

private:
  uint64_t m_state[2];
};

// The numbers where a carry goes all the way or a result is not less than the modulus
std::vector<Bytes> edges() {
  std::vector<Bytes> result;
  for (int high : {0x00, 0x7f, 0x80, 0xff}) {
    for (int middle : {0x00, 0xff}) {
      for (int low = 0; low < 256; low += low == 40 ? 180 : 1) {
        Bytes bytes;
        std::memset(bytes.data, middle, sizeof bytes.data);
        bytes.data[0] = static_cast<unsigned char>(low);
        bytes.data[31] = static_cast<unsigned char>(high);
        result.push_back(bytes);
      }
    }
  }
  return result;
}

class Digest {
public:
  void add(const Bytes& bytes) { m_data.insert(m_data.end(), std::begin(bytes.data), std::end(bytes.data)); }
  void add(int value) { m_data.push_back(static_cast<unsigned char>(value)); }

  void add(const ge_p2& point) {
    Bytes bytes;
    ge_tobytes(bytes.data, &point);
    add(bytes);
  }

  void add(const ge_p3& point) {
    Bytes bytes;
    ge_p3_tobytes(bytes.data, &point);
    add(bytes);
  }

  void add(const ge_p1p1& point) {
    ge_p2 p2;
    ge_p3 p3;
    ge_p1p1_to_p2(&p2, &point);
    ge_p1p1_to_p3(&p3, &point);
    add(p2);
    add(p3);
  }

  void expect(const std::string& expected) const {
    const std::string digest = Common::podToHex(cn_fast_hash(m_data.data(), m_data.size()));
    CHECK(digest == expected);
    if (digest != expected) {
      std::cout << "    " << digest << " in the place of " << expected << '\n';
    }
  }

private:
  std::vector<unsigned char> m_data;
};

void read(const Bytes& bytes, Digest& digest) {
  ge_p3 point;
  const int result = ge_frombytes_vartime(&point, bytes.data);
  digest.add(result == 0 ? 1 : 0);
  if (result == 0) {
    digest.add(point);
  }
}

void hashToPoint(const Bytes& bytes, Digest& digest) {
  ge_p2 point;
  ge_p1p1 point8;
  ge_fromfe_frombytes_vartime(&point, bytes.data);
  digest.add(point);
  ge_mul8(&point8, &point);
  digest.add(point8);
}

}

TEST("points are read and written as ever") {
  Digest digest;
  Numbers numbers(1);
  for (const Bytes& bytes : edges()) {
    read(bytes, digest);
  }
  for (int i = 0; i < 3000; ++i) {
    read(numbers.any(), digest);
  }
  digest.expect("71f33b70cc5598f716ae4dde397607f5c4e3ab3bd0b0ad0d71cf8ed33c0e882e");
}

TEST("a hash becomes the same point") {
  Digest digest;
  Numbers numbers(2);
  for (const Bytes& bytes : edges()) {
    hashToPoint(bytes, digest);
  }
  for (int i = 0; i < 3000; ++i) {
    hashToPoint(numbers.any(), digest);
  }
  digest.expect("5a9e12facc7131d94475f44c196fa7dc9fdd52d9003656d3175fad9978051426");
}

TEST("points are added and multiplied as ever") {
  Digest digest;
  Numbers numbers(3);
  for (int i = 0; i < 1000; ++i) {
    const ge_p3 a = numbers.point();
    const ge_p3 b = numbers.point();
    digest.add(a);

    ge_cached cached;
    ge_p1p1 sum;
    ge_p3_to_cached(&cached, &b);
    ge_add(&sum, &a, &cached);
    digest.add(sum);
    ge_sub(&sum, &a, &cached);
    digest.add(sum);
    ge_p3_to_cached(&cached, &a);
    ge_sub(&sum, &a, &cached); // nothing is left
    digest.add(sum);

    const Bytes x = numbers.scalar();
    const Bytes y = numbers.scalar();
    ge_p2 product;
    ge_scalarmult(&product, x.data, &a);
    digest.add(product);
    ge_double_scalarmult_base_vartime(&product, x.data, &a, y.data);
    digest.add(product);
    ge_dsmp table;
    ge_dsm_precomp(table, &b);
    ge_double_scalarmult_precomp_vartime(&product, x.data, &a, y.data, table);
    digest.add(product);
    ge_p2_dbl(&sum, &product);
    digest.add(sum);
  }
  digest.expect("a0880e8a534bd13a126a743dc3da416ea266fa8fab565f522aba90e6cb66bbdf");
}

TEST("small and strange factors work") {
  Digest digest;
  Numbers numbers(4);
  const ge_p3 point = numbers.point();
  for (int i = 0; i < 300; ++i) {
    // 0, 1, 2..., then a single bit in every place, the last bit is never set in a scalar
    Bytes factor{};
    if (i < 45) {
      factor.data[0] = static_cast<unsigned char>(i);
    } else {
      factor.data[(i - 45) / 8] = static_cast<unsigned char>(1 << (i - 45) % 8);
    }
    ge_p3 base;
    ge_p2 product;
    ge_scalarmult_base(&base, factor.data);
    digest.add(base);
    ge_scalarmult(&product, factor.data, &point);
    digest.add(product);
    ge_double_scalarmult_base_vartime(&product, factor.data, &point, factor.data);
    digest.add(product);
  }
  digest.expect("cd8bcbefe9f68ddb5d3ab24846842ee6ee032ed3942845ebfa120652733a51f5");
}

// Nothing is random in keys made of keys: a wallet finds its coins only if they are the same
TEST("keys of payments are the same") {
  Digest digest;
  Numbers numbers(5);
  const auto as = [](const auto& from, auto to) {
    static_assert(sizeof from == sizeof to);
    std::memcpy(&to, &from, sizeof to);
    return to;
  };
  for (int i = 0; i < 500; ++i) {
    const SecretKey viewSecret = as(numbers.scalar(), SecretKey());
    const SecretKey spendSecret = as(numbers.scalar(), SecretKey());
    PublicKey viewPublic;
    PublicKey spendPublic;
    CHECK(secret_key_to_public_key(viewSecret, viewPublic));
    CHECK(secret_key_to_public_key(spendSecret, spendPublic));
    KeyDerivation derivation;
    CHECK(generate_key_derivation(spendPublic, viewSecret, derivation));
    KeyDerivation other;
    CHECK(generate_key_derivation(viewPublic, spendSecret, other));
    CHECK(std::memcmp(&derivation, &other, sizeof other) == 0);

    PublicKey key;
    SecretKey secret;
    PublicKey keyOfSecret;
    CHECK(derive_public_key(derivation, i, spendPublic, key));
    derive_secret_key(derivation, i, spendSecret, secret);
    CHECK(secret_key_to_public_key(secret, keyOfSecret));
    CHECK(key == keyOfSecret);
    PublicKey spendAgain;
    CHECK(underive_public_key(derivation, i, key, spendAgain));
    CHECK(spendAgain == spendPublic);
    KeyImage image;
    generate_key_image(key, secret, image);
    digest.add(as(derivation, Bytes()));
    digest.add(as(key, Bytes()));
    digest.add(as(image, Bytes()));
  }
  digest.expect("a5ea9f688a0ba44d656961655cc13cdb2559e0b713ae2ebd11aff1f57e2674d2");
}

TEST("a ring is signed and a spoiled one is not believed") {
  for (size_t size : {1, 2, 10}) {
    std::vector<PublicKey> keys(size);
    std::vector<const PublicKey*> ring;
    SecretKey secret;
    const size_t mine = size / 2;
    for (size_t i = 0; i < size; ++i) {
      SecretKey other;
      generate_keys(keys[i], other);
      if (i == mine) {
        secret = other;
      }
      ring.push_back(&keys[i]);
    }
    KeyImage image;
    generate_key_image(keys[mine], secret, image);
    const Hash message = cn_fast_hash(&size, sizeof size);
    std::vector<Signature> signatures(size);
    generate_ring_signature(message, image, ring, secret, mine, signatures.data());
    CHECK(check_ring_signature(message, image, ring, signatures.data()));
    for (size_t bit = 0; bit < size * sizeof(Signature) * 8; bit += 37) {
      std::vector<Signature> spoiled = signatures;
      reinterpret_cast<unsigned char*>(spoiled.data())[bit / 8] ^= 1 << bit % 8;
      CHECK(!check_ring_signature(message, image, ring, spoiled.data()));
    }
    Hash otherMessage = message;
    otherMessage.data[0] ^= 1;
    CHECK(!check_ring_signature(otherMessage, image, ring, signatures.data()));
  }
}

int main() {
  return check::run();
}

// As it was before build 785, only the memory is not on the stack
static Crypto::Hash oldTreeHash(const std::vector<Crypto::Hash>& hashes) {
  const auto pair = [](const Crypto::Hash* two) { return Crypto::cn_fast_hash(two, 2 * sizeof *two); };
  const size_t count = hashes.size();
  if (count == 1) {
    return hashes[0];
  }
  if (count == 2) {
    return pair(hashes.data());
  }
  size_t cnt = count - 1;
  for (size_t i = 1; i < 8 * sizeof(size_t); i <<= 1) {
    cnt |= cnt >> i;
  }
  cnt &= ~(cnt >> 1);
  std::vector<Crypto::Hash> ints(hashes.begin(), hashes.begin() + (2 * cnt - count));
  ints.resize(cnt);
  for (size_t i = 2 * cnt - count, j = i; j < cnt; i += 2, ++j) {
    ints[j] = pair(&hashes[i]);
  }
  while (cnt > 2) {
    cnt >>= 1;
    for (size_t j = 0; j < cnt; ++j) {
      ints[j] = pair(&ints[2 * j]);
    }
  }
  return pair(ints.data());
}

TEST("the root of a list of payments is the same, however long the list is") {
  std::vector<Crypto::Hash> hashes(70000);
  for (size_t i = 0; i < hashes.size(); ++i) {
    hashes[i] = Crypto::cn_fast_hash(&i, sizeof i);
  }
  std::vector<size_t> counts{1023, 1024, 1025, 65535, 65536, 65537, 70000};
  for (size_t count = 1; count <= 300; ++count) {
    counts.push_back(count);
  }
  for (size_t count : counts) {
    Crypto::Hash root;
    Crypto::tree_hash(hashes.data(), count, root);
    CHECK(root == oldTreeHash(std::vector<Crypto::Hash>(hashes.begin(), hashes.begin() + count)));
  }
}
