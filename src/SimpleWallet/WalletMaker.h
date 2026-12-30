#pragma once

#include "Arguments.h"
#include "CryptoNoteCore/Currency.h"
#include "System/Dispatcher.h"

struct ChosenWallet {
  std::string path;
  std::string password;
  // It was given in the command line, so there is no sense in asking for it again
  bool isPasswordGiven = false;
};

// Finds out which wallet the person wants, asks for what is missing, makes the file if there is none yet. Afterwards there is a file of the
// present kind. False: the person wants to leave.
bool chooseWallet(const Arguments& arguments, const CryptoNote::Currency& currency, System::Dispatcher& dispatcher, ChosenWallet& chosen);
