#pragma once

#include <string>

#include "CryptoNote.h"

// A lasting secret out of a hardware key: FIDO2 with the extension hmac-secret, by means of Windows (webauthn.dll). Trezor Model T, Safe 3 and
// Safe 5 are such keys, YubiKey and others too.
//
// The key makes a record and gives its number, that is no secret. By the number and a salt it answers with the same 32 bytes again and again, but
// only to a person who has touched it and typed its PIN. Trezor makes the answer of its own recovery words, so a new one with the same words gives
// the same answer. Other keys have no copy.
//
// All of it is shown and waited for by Windows itself, for two minutes at most.
namespace HardwareKey {

// Windows 11 22H2 or newer
bool isPossible();

// Makes a record. The result is what secretOf needs, it lies open in the file. user is shown on the screen of the key. Throws with a text for people
std::string make(const std::string& user);
Crypto::Hash secretOf(const std::string& record);

// Whether the answer of a key to a new record (authenticatorData) says that there is a secret. For the checks
bool hasSecret(const std::string& authenticatorData);

}
