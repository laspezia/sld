// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// --------------------------------///
#pragma once

#include <map>
#include <unordered_map>

#include "CryptoNoteConfig.h"

#include "ITransfersContainer.h"
#include "IWallet.h"
#include "IWalletLegacy.h" //TODO: make common types for all of our APIs (such as PublicKey, KeyPair, etc)

#include "Common/MultiIndex.h"
// --------------------------------///

namespace CryptoNote {

struct WalletRecord {
  Crypto::PublicKey spendPublicKey;
  Crypto::SecretKey spendSecretKey;
  CryptoNote::ITransfersContainer* container = nullptr;
  uint64_t pendingBalance = 0;
  uint64_t actualBalance = 0;
  time_t creationTimestamp;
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
