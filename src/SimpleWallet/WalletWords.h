#pragma once

#include <ostream>
#include <string>

#include "CryptoNote.h"
#include "CryptoNoteCore/Currency.h"

// What is said about secrets, the same words wherever it is

// Whatever is not a clear yes is a no, the end of the input too
bool askYesNo(const std::string& question);

// The words, or that there are none: only a wallet whose view key is made from the spend key can be written in words
void tellSeed(const Crypto::SecretKey& spend, const Crypto::SecretKey& view);
// Empty if there are none
std::string seedOf(const Crypto::SecretKey& spend, const Crypto::SecretKey& view);

void tellKeys(std::ostream& out, const CryptoNote::KeyPair& spend, const CryptoNote::KeyPair& view);

// A wallet that has never been in a computer, except for this moment
void tellPaper(std::ostream& out, const CryptoNote::Currency& currency);
