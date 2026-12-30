#include "HardwareKey.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "Common/StringTools.h"
#include "crypto/crypto.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <webauthn.h>
#endif

namespace HardwareKey {

bool hasSecret(const std::string& data) {
  // The hash of the site (32), flags (1), a counter (4), the kind of the key (16), the length of the number (2), the number, the public key, and
  // after them extensions in CBOR: a word of eleven letters and "true"
  constexpr size_t FLAGS = 32;
  constexpr size_t NUMBER_SIZE = 53;
  constexpr unsigned char HAS_EXTENSIONS = 0x80;
  if (data.size() < NUMBER_SIZE + 2 || (static_cast<unsigned char>(data[FLAGS]) & HAS_EXTENSIONS) == 0) {
    return false;
  }
  const size_t begin = NUMBER_SIZE + 2 + static_cast<unsigned char>(data[NUMBER_SIZE]) * 256 + static_cast<unsigned char>(data[NUMBER_SIZE + 1]);
  return begin < data.size() && data.find("\x6bhmac-secret\xf5", begin) != std::string::npos;
}

#if defined(_WIN32) && defined(WEBAUTHN_API_CURRENT_VERSION) && WEBAUTHN_API_CURRENT_VERSION >= 8

namespace {

// The key ties the record to this name. If it is ever changed, no wallet with a key will open
constexpr wchar_t SITE[] = L"wallet.soldo.local";
constexpr wchar_t SITE_NAME[] = L"Soldo wallet";

constexpr DWORD API_NEEDED = 4;  // a salt for hmac-secret is taken since this version
constexpr DWORD API_HINTS = 8;   // it can be said that a key is meant, not a telephone
// Before this one Windows passes the request for hmac-secret to the key only if the record is to be kept on the key itself: the record is made, but
// there is no secret in it. See winhello.c of libfido2; seen on 24H2 build 26100.3476 with Trezor Model T
constexpr DWORD API_LOOSE = 9;
constexpr DWORD WAIT_MS = 120000;
constexpr DWORD KEY_TRANSPORTS = WEBAUTHN_CTAP_TRANSPORT_USB | WEBAUTHN_CTAP_TRANSPORT_NFC | WEBAUTHN_CTAP_TRANSPORT_BLE;
constexpr unsigned char PERSON_VERIFIED = 0x04;

struct Library {
  decltype(&WebAuthNGetApiVersionNumber) version = nullptr;
  decltype(&WebAuthNAuthenticatorMakeCredential) make = nullptr;
  decltype(&WebAuthNAuthenticatorGetAssertion) get = nullptr;
  decltype(&WebAuthNFreeCredentialAttestation) freeMade = nullptr;
  decltype(&WebAuthNFreeAssertion) freeGot = nullptr;
  decltype(&WebAuthNGetErrorName) errorName = nullptr;

  Library() {
    // Only from the folder of Windows: one put next to the program would get the secret
    const HMODULE module = LoadLibraryExW(L"webauthn.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) {
      return;
    }
    const auto find = [&](auto& function, const char* name) { function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(GetProcAddress(module, name)); };
    find(version, "WebAuthNGetApiVersionNumber");
    find(make, "WebAuthNAuthenticatorMakeCredential");
    find(get, "WebAuthNAuthenticatorGetAssertion");
    find(freeMade, "WebAuthNFreeCredentialAttestation");
    find(freeGot, "WebAuthNFreeAssertion");
    find(errorName, "WebAuthNGetErrorName");
  }
  DWORD api() const { return version != nullptr && make != nullptr && get != nullptr && freeMade != nullptr && freeGot != nullptr && errorName != nullptr ? version() : 0; }
};

const Library& library() {
  static const Library one;
  return one;
}

void check(HRESULT result) {
  if (SUCCEEDED(result)) {
    return;
  }
  const std::wstring name = library().errorName(result);
  char code[60];
  std::snprintf(code, sizeof code, " (%ls %08lx, WebAuthn %lu)", name.c_str(), static_cast<unsigned long>(result), library().api());
  if (name == L"NotAllowedError") {
    throw std::runtime_error(std::string("The key did not answer: it was cancelled, the time is over, or it is another key") + code);
  }
  if (name == L"ConstraintError" || name == L"NotSupportedError") {
    throw std::runtime_error(std::string("This key does not fit: FIDO2 with hmac-secret and a PIN or a fingerprint is needed") + code);
  }
  throw std::runtime_error(std::string("The key did not answer") + code);
}

void checkPossible() {
  if (!isPossible()) {
    throw std::runtime_error("This Windows cannot work with hardware keys, Windows 11 22H2 or newer is needed");
  }
}

HWND window() {
  const HWND ours = GetConsoleWindow();
  return ours != nullptr && IsWindowVisible(ours) ? ours : GetForegroundWindow();
}

// The key signs this. We do not need its signature, but it does not answer without it
struct ClientData {
  explicit ClientData(const std::string& type) :
    json("{\"type\":\"" + type + "\",\"challenge\":\"" + Common::podToHex(Crypto::rand<Crypto::Hash>()) + "\",\"origin\":\"https://wallet.soldo.local\"}"),
    data{WEBAUTHN_CLIENT_DATA_CURRENT_VERSION, static_cast<DWORD>(json.size()), reinterpret_cast<BYTE*>(json.data()), WEBAUTHN_HASH_ALGORITHM_SHA_256} {}
  ClientData(const ClientData&) = delete;

  std::string json;
  WEBAUTHN_CLIENT_DATA data;
};

std::string bytes(const BYTE* data, DWORD size) { return data == nullptr ? std::string() : std::string(reinterpret_cast<const char*>(data), size); }

// The record in the file: the version, the salt, the number
constexpr char VERSION = 1;

}

bool isPossible() { return library().api() >= API_NEEDED; }

std::string make(const std::string& user) {
  checkPossible();
  const DWORD api = library().api();
  const WEBAUTHN_RP_ENTITY_INFORMATION site{WEBAUTHN_RP_ENTITY_INFORMATION_CURRENT_VERSION, SITE, SITE_NAME, nullptr};
  // By a name a record kept on the key would wipe out that of another wallet of the same person
  auto id = Crypto::rand<Crypto::Hash>();
  const std::wstring name(user.begin(), user.end());
  const WEBAUTHN_USER_ENTITY_INFORMATION person{WEBAUTHN_USER_ENTITY_INFORMATION_CURRENT_VERSION, 16, id.data, name.c_str(), nullptr, name.c_str()};
  // All the keys know this one, and we do not use the signature
  WEBAUTHN_COSE_CREDENTIAL_PARAMETER algorithm{WEBAUTHN_COSE_CREDENTIAL_PARAMETER_CURRENT_VERSION, WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY, WEBAUTHN_COSE_ALGORITHM_ECDSA_P256_WITH_SHA256};
  const WEBAUTHN_COSE_CREDENTIAL_PARAMETERS algorithms{1, &algorithm};
  const ClientData client("webauthn.create");
  BOOL yes = TRUE;
  WEBAUTHN_EXTENSION extension{WEBAUTHN_EXTENSIONS_IDENTIFIER_HMAC_SECRET, sizeof yes, &yes};

  WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS options{};
  options.dwVersion = WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_2;
  options.dwTimeoutMilliseconds = WAIT_MS;
  options.Extensions = {1, &extension};
  options.dwAuthenticatorAttachment = WEBAUTHN_AUTHENTICATOR_ATTACHMENT_CROSS_PLATFORM;
  options.bRequireResidentKey = api < API_LOOSE;
  // There are two secrets in a record, with a person verified and without. Always the first one
  options.dwUserVerificationRequirement = WEBAUTHN_USER_VERIFICATION_REQUIREMENT_REQUIRED;
  options.dwAttestationConveyancePreference = WEBAUTHN_ATTESTATION_CONVEYANCE_PREFERENCE_NONE;
  LPCWSTR hint = WEBAUTHN_CREDENTIAL_HINT_SECURITY_KEY;
  if (api >= API_HINTS) {
    options.dwVersion = WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_8;
    options.cCredentialHints = 1;
    options.ppwszCredentialHints = &hint;
  }

  for (;;) {
    PWEBAUTHN_CREDENTIAL_ATTESTATION made = nullptr;
    check(library().make(window(), &site, &person, &algorithms, &client.data, &options, &made));
    const std::string answer = bytes(made->pbAuthenticatorData, made->cbAuthenticatorData);
    const std::string number = bytes(made->pbCredentialId, made->cbCredentialId);
    const DWORD transport = made->dwVersion >= WEBAUTHN_CREDENTIAL_ATTESTATION_VERSION_3 ? made->dwUsedTransport : 0;
    library().freeMade(made);
    if (transport != 0 && (transport & KEY_TRANSPORTS) == 0) {
      throw std::runtime_error("That was a telephone or Windows itself, a separate hardware key is needed");
    }
    if (!number.empty() && hasSecret(answer)) {
      const auto salt = Crypto::rand<Crypto::Hash>();
      return VERSION + std::string(reinterpret_cast<const char*>(salt.data), sizeof salt.data) + number;
    }
    if (options.bRequireResidentKey) {
      throw std::runtime_error("This key does not fit, it has no hmac-secret");
    }
    // Once more, now with the record kept on the key
    options.bRequireResidentKey = TRUE;
  }
}

Crypto::Hash secretOf(const std::string& record) {
  constexpr size_t SALT = sizeof(Crypto::Hash::data);
  if (record.size() <= 1 + SALT || record[0] != VERSION) {
    throw std::runtime_error("The record of the hardware key is damaged or was made by a newer program");
  }
  checkPossible();
  std::string salt = record.substr(1, SALT);
  std::string number = record.substr(1 + SALT);
  const auto data = [](std::string& text) { return reinterpret_cast<BYTE*>(text.data()); };

  const ClientData client("webauthn.get");
  WEBAUTHN_CREDENTIAL old{WEBAUTHN_CREDENTIAL_CURRENT_VERSION, static_cast<DWORD>(number.size()), data(number), WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY};
  // With the ways to get to it Windows does not ask first whether it is in a telephone
  WEBAUTHN_CREDENTIAL_EX there{WEBAUTHN_CREDENTIAL_EX_CURRENT_VERSION, static_cast<DWORD>(number.size()), data(number), WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY, KEY_TRANSPORTS};
  PWEBAUTHN_CREDENTIAL_EX first = &there;
  WEBAUTHN_CREDENTIAL_LIST list{1, &first};
  WEBAUTHN_HMAC_SECRET_SALT one{static_cast<DWORD>(salt.size()), data(salt), 0, nullptr};
  WEBAUTHN_HMAC_SECRET_SALT_VALUES salts{&one, 0, nullptr};

  WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options{};
  options.dwVersion = WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS_VERSION_6;
  options.dwTimeoutMilliseconds = WAIT_MS;
  options.CredentialList = {1, &old};
  options.pAllowCredentialList = &list;
  options.dwAuthenticatorAttachment = WEBAUTHN_AUTHENTICATOR_ATTACHMENT_CROSS_PLATFORM;
  options.dwUserVerificationRequirement = WEBAUTHN_USER_VERIFICATION_REQUIREMENT_REQUIRED;
  // The salt goes to the key as it is, without what browsers do with it
  options.dwFlags = WEBAUTHN_AUTHENTICATOR_HMAC_SECRET_VALUES_FLAG;
  options.pHmacSecretSaltValues = &salts;
  LPCWSTR hint = WEBAUTHN_CREDENTIAL_HINT_SECURITY_KEY;
  if (library().api() >= API_HINTS) {
    options.dwVersion = WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS_VERSION_8;
    options.cCredentialHints = 1;
    options.ppwszCredentialHints = &hint;
  }

  PWEBAUTHN_ASSERTION got = nullptr;
  check(library().get(window(), SITE, &client.data, &options, &got));
  Crypto::Hash secret{};
  // The flags are right after the hash of the site
  const bool isVerified = got->cbAuthenticatorData > 32 && (got->pbAuthenticatorData[32] & PERSON_VERIFIED) != 0;
  const bool isThere = got->dwVersion >= WEBAUTHN_ASSERTION_VERSION_3 && got->pHmacSecret != nullptr && got->pHmacSecret->cbFirst == sizeof secret.data;
  if (isThere) {
    std::memcpy(secret.data, got->pHmacSecret->pbFirst, sizeof secret.data);
    SecureZeroMemory(got->pHmacSecret->pbFirst, got->pHmacSecret->cbFirst);
  }
  library().freeGot(got);
  if (!isThere || !isVerified) {
    throw std::runtime_error(isThere ? "The key did not make sure who you are, a PIN or a fingerprint is needed" : "There is no secret in the answer of the key");
  }
  return secret;
}

#else

bool isPossible() { return false; }

std::string make(const std::string&) { throw std::runtime_error("Hardware keys work only in Windows 11"); }

Crypto::Hash secretOf(const std::string&) { throw std::runtime_error("This wallet is locked with a hardware key, it can be opened only in Windows 11. Anywhere else the seed brings it back"); }

#endif

}
