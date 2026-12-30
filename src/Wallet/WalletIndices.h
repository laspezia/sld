// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// --------------------------------///
#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <unordered_map>

#include "CryptoNoteConfig.h"

#include "ITransfersContainer.h"
#include "IWallet.h"

#include "Common/MultiIndex.h"
#include "crypto/chacha.h"
// --------------------------------///

namespace CryptoNote {

// A key without a date is looked for from the beginning. Not from the year 1970: a node of build 782 finds no blocks at all for that.
inline uint64_t scanFrom(uint64_t creationTimestamp) {
  return std::max(creationTimestamp, FIRST_BLOCK_TIMESTAMP_Z) - ACCOUNT_CREATE_TIME_ACCURACY;
}

// How the key of the file is made of the password. The salt and the memory it takes make guessing slow: before version 6 it was one quick hash,
// the same for everybody with the same password.
struct FileLock {
  Crypto::Hash salt{};
  uint32_t memoryKb = 0;
  uint32_t passes = 0;
  // The record of the hardware key that is needed besides the password, see HardwareKey.h. Empty if there is none
  std::string device;
  Crypto::Hash deviceSecret{};

  // Making it takes a noticeable time, and the file is saved often
  bool isReady = false;
  Crypto::chacha_key key{};
};

// Gets the secret out of the hardware key. Throws if there is nobody to touch it
using AskDevice = std::function<Crypto::Hash(const std::string& record)>;

struct WalletRecord {
  Crypto::PublicKey spendPublicKey;
  Crypto::SecretKey spendSecretKey;
  CryptoNote::ITransfersContainer* container = nullptr;
  uint64_t pendingBalance = 0;
  uint64_t actualBalance = 0;
  time_t creationTimestamp;
  uint32_t number = WALLET_FOREIGN_ADDRESS;
  std::string label;
};

struct RandomAccessIndex {};
struct KeysIndex {};
struct TransfersContainerIndex {};

struct WalletIndex {};
struct TransactionOutputIndex {};
struct BlockHeightIndex {};

struct TransactionHashIndex {};
struct TransactionIndex {};
struct BlockHashIndex {};

typedef Common::MultiIndex<
  WalletRecord,
  Common::Sequence<RandomAccessIndex>,
  Common::HashedUnique<KeysIndex, &WalletRecord::spendPublicKey>,
  Common::HashedUnique<TransfersContainerIndex, &WalletRecord::container>
> WalletsContainer;

struct UnlockTransactionJob {
  uint32_t blockHeight;
  CryptoNote::ITransfersContainer* container;
  Crypto::Hash transactionHash;
};

typedef Common::MultiIndex<
  UnlockTransactionJob,
  Common::Ordered<BlockHeightIndex, &UnlockTransactionJob::blockHeight>,
  Common::Hashed<TransactionHashIndex, &UnlockTransactionJob::transactionHash>
> UnlockTransactionJobs;

typedef Common::MultiIndex<
  CryptoNote::WalletTransaction,
  Common::Sequence<RandomAccessIndex>,
  Common::HashedUnique<TransactionIndex, &CryptoNote::WalletTransaction::hash>,
  Common::Ordered<BlockHeightIndex, &CryptoNote::WalletTransaction::blockHeight>
> WalletTransactions;

typedef std::pair<size_t, CryptoNote::WalletTransfer> TransactionTransferPair;
typedef std::vector<TransactionTransferPair> WalletTransfers;
typedef std::map<size_t, CryptoNote::Transaction> UncommitedTransactions;

// --------------------------------///
}
// --------------------------------///
// --------------------------------///
// --------------------------------///
