#pragma once

#include <string>
#include <vector>

#include "Common/JsonValue.h"
#include "CryptoNoteCore/Currency.h"
#include "Logging/LoggerRef.h"
#include "Rpc/HttpServer.h"
#include "Wallet/OpenWallet.h"

namespace CryptoNote {

// The wallet for programs: a shop, an exchange, a script. Requests are JSON-RPC 2.0 at /json_rpc, payments-quick-start-EN.md of laspezia/DOC lists them.
//
// A parameter with a name that the method does not know is an error: a misspelt "anonymity" would otherwise be silently replaced by the usual one.
//
// The names with small letters, "getbalance", "transfer" and others, are those of sldw before build 787. Scripts use them, so they answer as they did,
// letter for letter, and forgive what they forgave.
class WalletServer : public HttpServer {
public:
  WalletServer(System::Dispatcher& dispatcher, const Currency& currency, OpenWallet& wallet, Logging::ILogger& log);

  void processRequest(const HttpRequest& request, HttpResponse& response) override;
  // One request and its answer, without the network
  Common::JsonValue answer(const std::string& request);

private:
  using Json = Common::JsonValue;
  class Parameters;
  struct Method;
  static const std::vector<Method>& methods();

  Json getStatus(const Parameters& parameters);
  Json getAddresses(const Parameters& parameters);
  Json createAddress(const Parameters& parameters);
  Json deleteAddress(const Parameters& parameters);
  Json validateAddress(const Parameters& parameters);
  Json getBalance(const Parameters& parameters);
  Json getBlockHashes(const Parameters& parameters);
  Json getTransactions(const Parameters& parameters);
  Json getTransactionHashes(const Parameters& parameters);
  Json getTransaction(const Parameters& parameters);
  Json getUnconfirmedTransactionHashes(const Parameters& parameters);
  Json sendTransaction(const Parameters& parameters);
  Json createDelayedTransaction(const Parameters& parameters);
  Json getDelayedTransactionHashes(const Parameters& parameters);
  Json deleteDelayedTransaction(const Parameters& parameters);
  Json sendDelayedTransaction(const Parameters& parameters);
  Json optimize(const Parameters& parameters);
  Json reset(const Parameters& parameters);
  Json save(const Parameters& parameters);

  Json oldGetBalance(const Parameters& parameters);
  Json oldTransfer(const Parameters& parameters);
  Json oldGetTransfers(const Parameters& parameters);
  Json oldGetPayments(const Parameters& parameters);
  Json oldGetMessages(const Parameters& parameters);
  Json oldGetHeight(const Parameters& parameters);

  std::vector<TransactionsInBlockInfo> findTransactions(const Parameters& parameters);
  TransactionParameters readPayment(const Parameters& parameters);
  std::string checkedAddress(const std::string& text) const;
  Json tellTransaction(const WalletTransactionWithTransfers& item) const;
  Json tellSent(size_t transactionId);
  size_t delayedTransaction(const Parameters& parameters);
  // The payment has gone out already, so it is no failure if the file cannot be written: it would be made once more
  void saveAfterPayment(Json& result);

  const Currency& m_currency;
  OpenWallet& m_wallet;
  Logging::LoggerRef m_log;
};

}
