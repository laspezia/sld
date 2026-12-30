#include "OldWalletFile.h"

#include "CryptoNoteCore/CryptoNoteSerialization.h"
#include "Serialization/ISerializer.h"
#include "Serialization/SerializationOverloads.h"

namespace CryptoNote {

void OldWalletKeys::serialize(ISerializer& s) {
  s(creationTimestamp, "creation_timestamp");
  s(spendPublicKey, "spend_public_key");
  s(spendSecretKey, "spend_secret_key");
  s(viewPublicKey, "view_public_key");
  s(viewSecretKey, "view_secret_key");
}

void OldWalletTransaction::serialize(ISerializer& s) {
  s(firstTransfer, "first_transfer_id");
  s(transferCount, "transfer_count");
  // There were deposits in the plans once
  uint64_t firstDeposit = 0;
  uint64_t depositCount = 0;
  s(firstDeposit, "first_deposit_id");
  s(depositCount, "deposit_count");

  s(transaction.totalAmount, "total_amount");
  s(transaction.fee, "fee");
  s(transaction.hash, "hash");
  s(transaction.isBase, "is_coinbase");
  serializeBlockHeight(s, transaction.blockHeight, "block_height");
  s(transaction.timestamp, "timestamp");
  s(transaction.unlockTime, "unlock_time");
  s(transaction.extra, "extra");

  enum class State : uint8_t { ACTIVE, DELETED, SENDING, CANCELLED, FAILED };
  uint8_t state = 0;
  s(state, "state");
  transaction.state = state == static_cast<uint8_t>(State::ACTIVE) ? WalletTransactionState::SUCCEEDED
    : state == static_cast<uint8_t>(State::FAILED) ? WalletTransactionState::FAILED : WalletTransactionState::CANCELLED;

  s(transaction.messages, "messages");
}

void OldWalletTransfer::serialize(ISerializer& s) {
  s(address, "address");
  s(amount, "amount");
}

}
