#pragma once

#include <cstdint>
#include <string>
#include <vector>

// What was asked in the command line
struct Arguments {
  // Which wallet, exactly one of these or none
  std::string openFile;
  std::string newFile;
  // 0 if it was not said, otherwise what the new file is made of: 's' the seed, 'k' two keys, 'l' the long key, 'r' only for looking
  char kind = 0;
  std::string password;
  // An empty one is a password too, some old wallets have it
  bool isPasswordGiven = false;
  std::string seed;
  std::string spendKey;
  std::string viewKey;
  std::string legacyKey;
  std::string address;
  uint32_t walletNumber = 0;
  uint32_t addresses = 1;
  bool isBackupWanted = false;

  std::string nodeHost;
  uint16_t nodePort = 0;
  bool isTestnet = false;

  bool isSilent = false;
  uint32_t logLevel = 0;
  std::string logFile;
  std::vector<std::string> command;

  // For programs, see WalletServer
  bool isService = false;
  std::string rpcIp;
  uint16_t rpcPort = 0;
  std::string rpcUser;
  std::string rpcPassword;
  // The two passwords in a file, so that nobody sees them in the list of processes
  std::string passwordFile;
};

// False: there is nothing more to do, the help or the version was asked for. Throws if something is wrong.
bool readArguments(int argc, const char* const argv[], Arguments& result);

// The first line is the password of the wallet, the second one is that for programs. The service of Windows has them hidden, see writePasswords.
void readPasswords(Arguments& arguments);
#ifdef _WIN32
void writePasswords(const std::string& path, const std::string& password, const std::string& rpcPassword);
#endif
