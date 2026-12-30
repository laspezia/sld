#include "WalletServer.h"

#include <algorithm>
#include <ctime>
#include <limits>
#include <set>
#include <stdexcept>

#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteBasicImpl.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/TransactionExtra.h"
#include "NodeRpcProxy/NodeRpcProxy.h"
#include "System/EventLock.h"
#include "Wallet/WalletErrors.h"
#include "Wallet/WalletUtils.h"
#include "crypto/crypto.h"

namespace CryptoNote {

namespace {

constexpr int64_t PARSE_ERROR = -32700;
constexpr int64_t INVALID_REQUEST = -32600;
constexpr int64_t METHOD_NOT_FOUND = -32601;
constexpr int64_t INVALID_PARAMETERS = -32602;
constexpr int64_t WALLET_REFUSED = -32000;
// Those of the methods that were here before build 787
constexpr int64_t OLD_REFUSED = -1;
constexpr int64_t OLD_NOT_SENT = -4;
constexpr int64_t OLD_WRONG_PAYMENT_ID = -5;

constexpr int64_t DEFAULT_ANONYMITY = 5;
// So many payments to oneself are made by one request to join small coins, unless it asks for another number
constexpr int64_t DEFAULT_OPTIMIZE_COUNT = 10;

struct Refusal : std::runtime_error {
  Refusal(int64_t code, const std::string& what) : std::runtime_error(what), code(code) {}
  int64_t code;
};

[[noreturn]] void refuse(const std::string& what) { throw Refusal(INVALID_PARAMETERS, what); }

Common::JsonValue object() { return Common::JsonValue(Common::JsonValue::OBJECT); }
Common::JsonValue array() { return Common::JsonValue(Common::JsonValue::ARRAY); }
Common::JsonValue number(uint64_t value) { return Common::JsonValue(static_cast<int64_t>(value)); }

Common::JsonValue errorAnswer(int64_t code, const std::string& what) {
  Common::JsonValue error = object();
  error.insert("code", Common::JsonValue(code));
  error.insert("message", Common::JsonValue(what));
  return error;
}

Crypto::Hash hashOf(const std::string& text, const std::string& name) {
  Crypto::Hash hash;
  if (!Common::podFromHex(text, hash)) {
    refuse("\"" + name + "\" has 64 characters 0-9 and a-f");
  }
  return hash;
}

std::string paymentIdOf(const std::string& extra) {
  Crypto::Hash id;
  return getPaymentIdFromTxExtra(Common::asBinaryArray(extra), id) ? Common::podToHex(id) : std::string();
}

}

// ---------------------------------------------------------------------------------------------------------------------
// REQUESTS
// ---------------------------------------------------------------------------------------------------------------------

class WalletServer::Parameters {
public:
  explicit Parameters(const Json& values) : m_values(values) {}

  bool has(const std::string& name) const { return m_values.contains(name) && !m_values(name).isNil(); }

  std::string text(const std::string& name, const std::string& otherwise = {}) const {
    if (!has(name)) {
      return otherwise;
    }
    if (!m_values(name).isString()) {
      refuse("\"" + name + "\" has to be a string");
    }
    return m_values(name).getString();
  }

  std::string neededText(const std::string& name) const {
    const std::string value = text(name);
    if (value.empty()) {
      refuse("\"" + name + "\" is needed");
    }
    return value;
  }

  uint64_t number(const std::string& name, int64_t otherwise, int64_t least = 0, int64_t most = std::numeric_limits<int64_t>::max()) const {
    if (!has(name)) {
      return static_cast<uint64_t>(otherwise);
    }
    if (!m_values(name).isInteger() || m_values(name).getInteger() < least || m_values(name).getInteger() > most) {
      refuse("\"" + name + "\" has to be a whole number from " + std::to_string(least) + (most == std::numeric_limits<int64_t>::max() ? "" : " to " + std::to_string(most)));
    }
    return static_cast<uint64_t>(m_values(name).getInteger());
  }

  uint64_t neededNumber(const std::string& name, int64_t least, int64_t most = std::numeric_limits<int64_t>::max()) const {
    if (!has(name)) {
      refuse("\"" + name + "\" is needed");
    }
    return number(name, 0, least, most);
  }

  bool flag(const std::string& name, bool otherwise) const {
    if (!has(name)) {
      return otherwise;
    }
    if (!m_values(name).isBool()) {
      refuse("\"" + name + "\" has to be true or false");
    }
    return m_values(name).getBool();
  }

  std::vector<std::string> texts(const std::string& name) const {
    std::vector<std::string> result;
    for (const Json& item : items(name)) {
      if (!item.isString()) {
        refuse("\"" + name + "\" has to be a list of strings");
      }
      result.push_back(item.getString());
    }
    return result;
  }

  std::vector<Json> items(const std::string& name) const {
    if (!has(name)) {
      return {};
    }
    if (!m_values(name).isArray()) {
      refuse("\"" + name + "\" has to be a list");
    }
    return m_values(name).getArray();
  }

  void allowOnly(const std::vector<std::string>& names) const {
    for (const auto& [name, value] : m_values.getObject()) {
      if (std::find(names.begin(), names.end(), name) == names.end()) {
        refuse("there is no parameter \"" + name + "\" here");
      }
    }
  }

private:
  const Json& m_values;
};

struct WalletServer::Method {
  std::string name;
  std::vector<std::string> parameters;
  Json (WalletServer::*handler)(const Parameters&);
  // The code of its usual refusals, 0 for the present methods
  int64_t oldCode = 0;
};

const std::vector<WalletServer::Method>& WalletServer::methods() {
  static const std::vector<std::string> SEARCH = {"addresses", "blockHash", "firstBlockIndex", "blockCount", "paymentId"};
  static const std::vector<std::string> PAYMENT = {"addresses", "transfers", "changeAddress", "fee", "anonymity", "paymentId", "extra", "comment", "ttl", "unlockTime"};
  static const std::vector<Method> all = {
    {"getStatus", {}, &WalletServer::getStatus},
    {"getAddresses", {"details"}, &WalletServer::getAddresses},
    {"createAddress", {"label", "spendSecretKey", "spendPublicKey", "reset"}, &WalletServer::createAddress},
    {"deleteAddress", {"address"}, &WalletServer::deleteAddress},
    {"validateAddress", {"address"}, &WalletServer::validateAddress},
    {"getBalance", {"address"}, &WalletServer::getBalance},
    {"getBlockHashes", {"firstBlockIndex", "blockCount"}, &WalletServer::getBlockHashes},
    {"getTransactions", SEARCH, &WalletServer::getTransactions},
    {"getTransactionHashes", SEARCH, &WalletServer::getTransactionHashes},
    {"getTransaction", {"transactionHash"}, &WalletServer::getTransaction},
    {"getUnconfirmedTransactionHashes", {"addresses"}, &WalletServer::getUnconfirmedTransactionHashes},
    {"sendTransaction", PAYMENT, &WalletServer::sendTransaction},
    {"createDelayedTransaction", PAYMENT, &WalletServer::createDelayedTransaction},
    {"getDelayedTransactionHashes", {}, &WalletServer::getDelayedTransactionHashes},
    {"deleteDelayedTransaction", {"transactionHash"}, &WalletServer::deleteDelayedTransaction},
    {"sendDelayedTransaction", {"transactionHash"}, &WalletServer::sendDelayedTransaction},
    {"optimize", {"anonymity", "threshold", "count"}, &WalletServer::optimize},
    {"reset", {}, &WalletServer::reset},
    {"save", {}, &WalletServer::save},
    {"getbalance", {}, &WalletServer::oldGetBalance, OLD_REFUSED},
    {"transfer", {}, &WalletServer::oldTransfer, OLD_NOT_SENT},
    {"store", {}, &WalletServer::save, OLD_REFUSED},
    {"get_transfers", {}, &WalletServer::oldGetTransfers, OLD_REFUSED},
    {"get_payments", {}, &WalletServer::oldGetPayments, OLD_REFUSED},
    {"get_messages", {}, &WalletServer::oldGetMessages, OLD_REFUSED},
    {"get_height", {}, &WalletServer::oldGetHeight, OLD_REFUSED},
  };
  return all;
}

WalletServer::WalletServer(System::Dispatcher& dispatcher, const Currency& currency, OpenWallet& wallet, Logging::ILogger& log) :
  HttpServer(dispatcher, log), m_currency(currency), m_wallet(wallet), m_log(log, "WalletServer") {
}

void WalletServer::processRequest(const HttpRequest& request, HttpResponse& response) {
  // The path is /json_rpc, but nobody has ever looked at it, and scripts may use another one
  response.addHeader("Content-Type", "application/json");
  response.setStatus(HttpResponse::STATUS_200);
  response.setBody(answer(request.getBody()).toString());
}

Common::JsonValue WalletServer::answer(const std::string& text) {
  Json result = object();
  result.insert("jsonrpc", "2.0");
  result.insert("id", nullptr);

  Json request;
  try {
    request = Json::fromString(text);
  } catch (const std::exception&) {
    result.insert("error", errorAnswer(PARSE_ERROR, "This is not JSON"));
    return result;
  }

  std::string name = "?";
  int64_t refused = WALLET_REFUSED;
  bool isOld = false;
  try {
    if (!request.isObject() || !request.contains("method") || !request("method").isString()) {
      throw Refusal(INVALID_REQUEST, "\"method\" is needed");
    }
    if (request.contains("id")) {
      result.set("id", request("id"));
    }
    name = request("method").getString();
    const auto method = std::find_if(methods().begin(), methods().end(), [&](const Method& known) { return known.name == name; });
    if (method == methods().end()) {
      throw Refusal(METHOD_NOT_FOUND, "There is no method \"" + name + "\"");
    }
    isOld = method->oldCode != 0;
    refused = isOld ? method->oldCode : WALLET_REFUSED;
    // PHP writes an empty object as an empty list
    const bool isEmpty = !request.contains("params") || request("params").isNil() || (request("params").isArray() && request("params").size() == 0);
    const Json values = isEmpty ? object() : request("params");
    if (!values.isObject()) {
      refuse("\"params\" has to be an object");
    }
    const Parameters parameters(values);
    if (!isOld) {
      parameters.allowOnly(method->parameters);
    }

    System::EventLock lock(m_wallet.free());
    result.insert("result", (this->*method->handler)(parameters));
  } catch (const Refusal& e) {
    result.insert("error", errorAnswer(isOld && e.code == INVALID_PARAMETERS ? refused : e.code, e.what()));
  } catch (const std::system_error& e) {
    // The node may have taken the payment before that. If it is called a plain failure, it will be made once more
    const bool isUnknown = NodeRpcProxy::isAnswerLost(e.code());
    Json error = errorAnswer(refused, isUnknown ? "The connection with the node broke off. If this was a payment, it may have gone out all the same: look before you repeat it" : e.code().message());
    Json data = object();
    data.insert("application_code", number(static_cast<uint64_t>(e.code().value())));
    if (!isOld) {
      error.insert("data", data);
    }
    result.insert("error", error);
  } catch (const std::exception& e) {
    result.insert("error", errorAnswer(refused, e.what()));
  }
  if (result.contains("error")) {
    m_log(Logging::WARNING) << name << " is refused: " << result("error")("message").getString();
  } else {
    m_log(Logging::DEBUGGING) << name << " is done";
  }
  return result;
}

std::string WalletServer::checkedAddress(const std::string& text) const {
  if (!CryptoNote::validateAddress(text, m_currency)) {
    refuse("this is not a Soldo address: " + text);
  }
  return text;
}

// ---------------------------------------------------------------------------------------------------------------------
// ADDRESSES AND BALANCES
// ---------------------------------------------------------------------------------------------------------------------

Common::JsonValue WalletServer::getStatus(const Parameters&) {
  Json result = object();
  const uint32_t blocks = m_wallet->getBlockCount();
  result.insert("blockCount", number(blocks));
  result.insert("nodeBlockCount", number(m_wallet.node().getLocalBlockCount()));
  result.insert("knownBlockCount", number(m_wallet.node().getKnownBlockCount()));
  result.insert("peerCount", number(m_wallet.node().getPeerCount()));
  const std::vector<Crypto::Hash> last = blocks == 0 ? std::vector<Crypto::Hash>() : m_wallet->getBlockHashes(blocks - 1, 1);
  result.insert("lastBlockHash", last.empty() ? std::string() : Common::podToHex(last.back()));
  result.insert("addressCount", number(m_wallet->getAddressCount()));
  result.insert("isViewOnly", Json(m_wallet->isViewOnly()));
  return result;
}

Common::JsonValue WalletServer::getAddresses(const Parameters& parameters) {
  Json addresses = array();
  Json details = array();
  const bool isDetailed = parameters.flag("details", false);
  for (size_t i = 0; i < m_wallet->getAddressCount(); ++i) {
    const std::string address = m_wallet->getAddress(i);
    addresses.pushBack(address);
    if (isDetailed) {
      Json item = object();
      item.insert("address", address);
      item.insert("label", m_wallet->getAddressLabel(i));
      const uint32_t place = m_wallet->getAddressNumber(i);
      item.insert("number", place == WALLET_FOREIGN_ADDRESS ? Json(nullptr) : number(place));
      item.insert("availableBalance", number(m_wallet->getActualBalance(address)));
      item.insert("lockedAmount", number(m_wallet->getPendingBalance(address)));
      details.pushBack(std::move(item));
    }
  }
  Json result = object();
  result.insert("addresses", std::move(addresses));
  if (isDetailed) {
    result.insert("details", std::move(details));
  }
  return result;
}

Common::JsonValue WalletServer::createAddress(const Parameters& parameters) {
  const std::string secret = parameters.text("spendSecretKey");
  const std::string open = parameters.text("spendPublicKey");
  if (!secret.empty() && !open.empty()) {
    refuse("only one of \"spendSecretKey\" and \"spendPublicKey\" may be given");
  }

  std::string address;
  if (!secret.empty()) {
    Crypto::SecretKey key;
    if (!Common::podFromHex(secret, key) || !Crypto::check_skey(key) || key == NULL_SECRET_KEY) {
      refuse("\"spendSecretKey\" is wrong");
    }
    address = m_wallet->createAddress_WG(key, parameters.flag("reset", true));
  } else if (!open.empty()) {
    Crypto::PublicKey key;
    if (!Common::podFromHex(open, key) || !Crypto::check_key(key)) {
      refuse("\"spendPublicKey\" is wrong");
    }
    address = m_wallet->createAddress_WG(key);
  } else {
    address = m_wallet->createNextAddress();
  }

  // An address told to a customer has to outlive a crash
  try {
    if (parameters.has("label")) {
      m_wallet->setAddressLabel(m_wallet->getAddressCount() - 1, parameters.text("label"));
    }
    m_wallet.save();
  } catch (...) {
    m_wallet->deleteAddress(address);
    throw;
  }
  Json result = object();
  result.insert("address", address);
  return result;
}

Common::JsonValue WalletServer::deleteAddress(const Parameters& parameters) {
  m_wallet->deleteAddress(checkedAddress(parameters.neededText("address")));
  m_wallet.save();
  return object();
}

Common::JsonValue WalletServer::validateAddress(const Parameters& parameters) {
  Json result = object();
  result.insert("isValid", Json(CryptoNote::validateAddress(parameters.neededText("address"), m_currency)));
  return result;
}

Common::JsonValue WalletServer::getBalance(const Parameters& parameters) {
  const std::string address = parameters.text("address");
  Json result = object();
  result.insert("availableBalance", number(address.empty() ? m_wallet->getActualBalance() : m_wallet->getActualBalance(address)));
  result.insert("lockedAmount", number(address.empty() ? m_wallet->getPendingBalance() : m_wallet->getPendingBalance(address)));
  return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// WHAT HAS BEEN
// ---------------------------------------------------------------------------------------------------------------------

Common::JsonValue WalletServer::getBlockHashes(const Parameters& parameters) {
  Json hashes = array();
  const auto first = static_cast<uint32_t>(parameters.neededNumber("firstBlockIndex", 0, std::numeric_limits<uint32_t>::max()));
  for (const Crypto::Hash& hash : m_wallet->getBlockHashes(first, parameters.neededNumber("blockCount", 1, std::numeric_limits<uint32_t>::max()))) {
    hashes.pushBack(Common::podToHex(hash));
  }
  Json result = object();
  result.insert("blockHashes", std::move(hashes));
  return result;
}

std::vector<TransactionsInBlockInfo> WalletServer::findTransactions(const Parameters& parameters) {
  if (parameters.has("blockHash") == parameters.has("firstBlockIndex")) {
    refuse("one of \"blockHash\" and \"firstBlockIndex\" is needed");
  }
  const std::string paymentId = parameters.has("paymentId") ? Common::podToHex(hashOf(parameters.text("paymentId"), "paymentId")) : std::string();
  std::set<std::string> addresses;
  for (const std::string& address : parameters.texts("addresses")) {
    addresses.insert(checkedAddress(address));
  }

  const auto count = static_cast<size_t>(parameters.neededNumber("blockCount", 1, std::numeric_limits<uint32_t>::max()));
  std::vector<TransactionsInBlockInfo> blocks = parameters.has("blockHash") ? m_wallet->getTransactions(hashOf(parameters.text("blockHash"), "blockHash"), count)
    : m_wallet->getTransactions(static_cast<uint32_t>(parameters.neededNumber("firstBlockIndex", 0, std::numeric_limits<uint32_t>::max())), count);
  if (blocks.empty()) {
    throw std::system_error(make_error_code(error::OBJECT_NOT_FOUND));
  }
  for (TransactionsInBlockInfo& block : blocks) {
    std::erase_if(block.transactions, [&](const WalletTransactionWithTransfers& item) {
      return item.transaction.state == WalletTransactionState::DELETED || (!paymentId.empty() && paymentIdOf(item.transaction.extra) != paymentId) ||
        (!addresses.empty() && std::none_of(item.transfers.begin(), item.transfers.end(), [&](const WalletTransfer& transfer) { return addresses.count(transfer.address) != 0; }));
    });
  }
  return blocks;
}

Common::JsonValue WalletServer::getTransactions(const Parameters& parameters) {
  Json items = array();
  for (const TransactionsInBlockInfo& block : findTransactions(parameters)) {
    Json transactions = array();
    for (const WalletTransactionWithTransfers& item : block.transactions) {
      transactions.pushBack(tellTransaction(item));
    }
    Json item = object();
    item.insert("blockHash", Common::podToHex(block.blockHash));
    item.insert("transactions", std::move(transactions));
    items.pushBack(std::move(item));
  }
  Json result = object();
  result.insert("items", std::move(items));
  return result;
}

Common::JsonValue WalletServer::getTransactionHashes(const Parameters& parameters) {
  Json items = array();
  for (const TransactionsInBlockInfo& block : findTransactions(parameters)) {
    Json hashes = array();
    for (const WalletTransactionWithTransfers& item : block.transactions) {
      hashes.pushBack(Common::podToHex(item.transaction.hash));
    }
    Json item = object();
    item.insert("blockHash", Common::podToHex(block.blockHash));
    item.insert("transactionHashes", std::move(hashes));
    items.pushBack(std::move(item));
  }
  Json result = object();
  result.insert("items", std::move(items));
  return result;
}

Common::JsonValue WalletServer::getTransaction(const Parameters& parameters) {
  const WalletTransactionWithTransfers item = m_wallet->getTransaction(hashOf(parameters.neededText("transactionHash"), "transactionHash"));
  if (item.transaction.state == WalletTransactionState::DELETED) {
    throw std::system_error(make_error_code(error::OBJECT_NOT_FOUND));
  }
  Json result = object();
  result.insert("transaction", tellTransaction(item));
  return result;
}

Common::JsonValue WalletServer::getUnconfirmedTransactionHashes(const Parameters& parameters) {
  std::set<std::string> addresses;
  for (const std::string& address : parameters.texts("addresses")) {
    addresses.insert(checkedAddress(address));
  }
  Json hashes = array();
  for (const WalletTransactionWithTransfers& item : m_wallet->getUnconfirmedTransactions()) {
    if (addresses.empty() || std::any_of(item.transfers.begin(), item.transfers.end(), [&](const WalletTransfer& transfer) { return addresses.count(transfer.address) != 0; })) {
      hashes.pushBack(Common::podToHex(item.transaction.hash));
    }
  }
  Json result = object();
  result.insert("transactionHashes", std::move(hashes));
  return result;
}

Common::JsonValue WalletServer::tellTransaction(const WalletTransactionWithTransfers& item) const {
  const WalletTransaction& transaction = item.transaction;
  const uint32_t blocks = m_wallet->getBlockCount();
  Json result = object();
  result.insert("state", number(static_cast<uint64_t>(transaction.state)));
  result.insert("transactionHash", Common::podToHex(transaction.hash));
  result.insert("blockIndex", number(transaction.blockHeight));
  // A payment that waits for its block has none
  result.insert("confirmations", number(transaction.blockHeight < blocks ? blocks - transaction.blockHeight : 0));
  result.insert("timestamp", number(transaction.timestamp));
  result.insert("isBase", Json(transaction.isBase));
  result.insert("unlockTime", number(transaction.unlockTime));
  result.insert("amount", Json(transaction.totalAmount));
  result.insert("fee", number(transaction.fee));
  result.insert("extra", Common::toHex(transaction.extra.data(), transaction.extra.size()));
  result.insert("paymentId", paymentIdOf(transaction.extra));

  Json transfers = array();
  for (const WalletTransfer& transfer : item.transfers) {
    Json one = object();
    one.insert("type", number(static_cast<uint64_t>(transfer.type)));
    one.insert("address", transfer.address);
    one.insert("amount", Json(transfer.amount));
    transfers.pushBack(std::move(one));
  }
  result.insert("transfers", std::move(transfers));

  Json comments = array();
  for (const std::string& message : transaction.messages) {
    comments.pushBack(message);
  }
  result.insert("comments", std::move(comments));
  return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// PAYMENTS
// ---------------------------------------------------------------------------------------------------------------------

TransactionParameters WalletServer::readPayment(const Parameters& parameters) {
  TransactionParameters payment;
  for (const std::string& address : parameters.texts("addresses")) {
    payment.sourceAddresses.push_back(checkedAddress(address));
  }
  for (const Json& item : parameters.items("transfers")) {
    if (!item.isObject()) {
      refuse("\"transfers\" is a list of {\"address\": ..., \"amount\": ...}");
    }
    const Parameters transfer(item);
    transfer.allowOnly({"address", "amount", "comment"});
    payment.destinations.push_back({checkedAddress(transfer.neededText("address")), transfer.neededNumber("amount", 1)});
    for (const std::string& comment : {parameters.text("comment"), transfer.text("comment")}) {
      if (!comment.empty()) {
        payment.messages.push_back({comment, payment.destinations.back().address});
      }
    }
  }
  if (payment.destinations.empty()) {
    refuse("\"transfers\" is needed");
  }
  if (parameters.has("changeAddress")) {
    payment.changeDestination = checkedAddress(parameters.text("changeAddress"));
  } else if (!payment.sourceAddresses.empty()) {
    payment.changeDestination = payment.sourceAddresses[0];
  } else if (m_wallet->getAddressCount() > 0) {
    payment.changeDestination = m_wallet->getAddress(0);
  }

  payment.mixIn = parameters.number("anonymity", DEFAULT_ANONYMITY);
  payment.unlockTimestamp = parameters.number("unlockTime", 0);
  if (parameters.has("ttl")) {
    if (parameters.number("fee", 0) != 0) {
      refuse("a payment has either \"fee\" or \"ttl\"");
    }
    payment.ttl = static_cast<uint64_t>(std::time(nullptr)) + parameters.number("ttl", 0, 60, static_cast<int64_t>(m_currency.mempoolTxLiveTime()));
  } else {
    payment.fee = parameters.number("fee", static_cast<int64_t>(m_currency.minimumFee()), static_cast<int64_t>(m_currency.minimumFee()));
  }

  if (parameters.has("paymentId") && parameters.has("extra")) {
    refuse("only one of \"paymentId\" and \"extra\" may be given");
  }
  if (parameters.has("paymentId")) {
    BinaryArray extra;
    if (!createTxExtraWithPaymentId(parameters.text("paymentId"), extra)) {
      refuse("\"paymentId\" has 64 characters 0-9 and a-f");
    }
    payment.extra = Common::asString(extra);
  } else if (parameters.has("extra")) {
    BinaryArray extra;
    if (!Common::fromHex(parameters.text("extra"), extra)) {
      refuse("\"extra\" has only characters 0-9 and a-f, two for a byte");
    }
    payment.extra = Common::asString(extra);
  }
  return payment;
}

Common::JsonValue WalletServer::tellSent(size_t transactionId) {
  const WalletTransaction transaction = m_wallet->getTransaction(transactionId);
  Json result = object();
  result.insert("transactionHash", Common::podToHex(transaction.hash));
  result.insert("fee", number(transaction.fee));
  return result;
}

void WalletServer::saveAfterPayment(Json& result) {
  try {
    m_wallet.save();
  } catch (const std::exception& e) {
    m_log(Logging::ERROR) << "A payment has been sent, but the wallet could not be saved: " << e.what();
    result.insert("warning", std::string("The payment is sent, but the wallet could not be saved: ") + e.what());
  }
}

Common::JsonValue WalletServer::sendTransaction(const Parameters& parameters) {
  Json result = tellSent(m_wallet->transfer(readPayment(parameters)));
  saveAfterPayment(result);
  return result;
}

Common::JsonValue WalletServer::createDelayedTransaction(const Parameters& parameters) {
  return tellSent(m_wallet->makeTransaction(readPayment(parameters)));
}

Common::JsonValue WalletServer::getDelayedTransactionHashes(const Parameters&) {
  Json hashes = array();
  for (const size_t id : m_wallet->getDelayedTransactionIds()) {
    hashes.pushBack(Common::podToHex(m_wallet->getTransaction(id).hash));
  }
  Json result = object();
  result.insert("transactionHashes", std::move(hashes));
  return result;
}

size_t WalletServer::delayedTransaction(const Parameters& parameters) {
  const Crypto::Hash hash = hashOf(parameters.neededText("transactionHash"), "transactionHash");
  for (const size_t id : m_wallet->getDelayedTransactionIds()) {
    if (m_wallet->getTransaction(id).hash == hash) {
      return id;
    }
  }
  throw std::system_error(make_error_code(error::OBJECT_NOT_FOUND));
}

Common::JsonValue WalletServer::deleteDelayedTransaction(const Parameters& parameters) {
  m_wallet->rollbackUncommitedTransaction(delayedTransaction(parameters));
  return object();
}

Common::JsonValue WalletServer::sendDelayedTransaction(const Parameters& parameters) {
  m_wallet->commitTransaction(delayedTransaction(parameters));
  Json result = object();
  saveAfterPayment(result);
  return result;
}

Common::JsonValue WalletServer::optimize(const Parameters& parameters) {
  const uint64_t threshold = parameters.number("threshold", std::numeric_limits<int64_t>::max(), 1);
  const uint64_t anonymity = parameters.number("anonymity", DEFAULT_ANONYMITY);
  Json hashes = array();
  Json result = object();
  for (uint64_t left = parameters.number("count", DEFAULT_OPTIMIZE_COUNT, 1, 100); left > 0; --left) {
    size_t id;
    try {
      id = m_wallet->createFusionTransaction(threshold, anonymity);
    } catch (const std::system_error& e) {
      if (hashes.size() == 0) {
        throw;
      }
      result.insert("warning", e.code().message());
      break;
    }
    if (id == WALLET_INVALID_TRANSACTION_ID) {
      break;
    }
    hashes.pushBack(Common::podToHex(m_wallet->getTransaction(id).hash));
  }
  if (hashes.size() != 0) {
    saveAfterPayment(result);
  }
  result.insert("transactionHashes", std::move(hashes));
  const auto left = m_wallet->estimate(threshold);
  result.insert("coinCount", number(left.totalOutputCount));
  result.insert("readyCoinCount", number(left.fusionReadyCount));
  return result;
}

Common::JsonValue WalletServer::reset(const Parameters&) {
  m_wallet->rescan();
  m_wallet.save();
  return object();
}

Common::JsonValue WalletServer::save(const Parameters&) {
  m_wallet.save();
  return object();
}


// ---------------------------------------------------------------------------------------------------------------------
// AS IT WAS BEFORE BUILD 787
// ---------------------------------------------------------------------------------------------------------------------

Common::JsonValue WalletServer::oldGetBalance(const Parameters&) {
  const uint64_t actual = m_wallet->getActualBalance();
  const uint64_t pending = m_wallet->getPendingBalance();
  Json result = object();
  result.insert("locked_amount", number(pending));
  result.insert("available_balance", number(actual));
  result.insert("balance", number(actual + pending));
  result.insert("unlocked_balance", number(actual));
  return result;
}

Common::JsonValue WalletServer::oldTransfer(const Parameters& parameters) {
  TransactionParameters payment;
  for (const Json& item : parameters.items("destinations")) {
    if (!item.isObject()) {
      refuse("\"destinations\" is a list of {\"address\": ..., \"amount\": ...}");
    }
    const Parameters destination(item);
    if (!CryptoNote::validateAddress(destination.text("address"), m_currency)) {
      refuse("Bad address");
    }
    payment.destinations.push_back({destination.text("address"), destination.neededNumber("amount", 1)});
    if (!destination.text("message").empty()) {
      payment.messages.push_back({destination.text("message"), destination.text("address")});
    }
  }
  if (payment.destinations.empty()) {
    refuse("\"destinations\" is needed");
  }
  for (const Json& item : parameters.items("messages")) {
    const Parameters message(item);
    payment.messages.push_back({message.text("message"), checkedAddress(message.text("address"))});
  }
  if (const std::string id = parameters.text("payment_id"); !id.empty()) {
    BinaryArray extra;
    if (!createTxExtraWithPaymentId(id, extra)) {
      throw Refusal(OLD_WRONG_PAYMENT_ID, "Payment id has invalid format: \"" + id + "\", expected 64-character string");
    }
    payment.extra = Common::asString(extra);
  }
  payment.fee = parameters.number("fee", static_cast<int64_t>(m_currency.minimumFee()));
  payment.mixIn = parameters.number("mixin", DEFAULT_ANONYMITY);
  payment.unlockTimestamp = parameters.number("unlock_time", 0);
  if (const uint64_t seconds = parameters.number("ttl", 0); seconds != 0) {
    payment.ttl = static_cast<uint64_t>(std::time(nullptr)) + seconds;
  }
  // There was one address then, and its place is the first one
  payment.changeDestination = m_wallet->getAddress(0);

  Json result = object();
  result.insert("tx_hash", Common::podToHex(m_wallet->getTransaction(m_wallet->transfer(payment)).hash));
  Json ignore = object();
  saveAfterPayment(ignore);
  return result;
}

Common::JsonValue WalletServer::oldGetTransfers(const Parameters&) {
  std::set<std::string> mine;
  for (size_t i = 0; i < m_wallet->getAddressCount(); ++i) {
    mine.insert(m_wallet->getAddress(i));
  }
  Json transfers = array();
  for (size_t id = 0; id < m_wallet->getTransactionCount(); ++id) {
    const WalletTransaction transaction = m_wallet->getTransaction(id);
    if (transaction.state != WalletTransactionState::SUCCEEDED || transaction.blockHeight == WALLET_UNCONFIRMED_TRANSACTION_HEIGHT) {
      continue;
    }
    std::string address;
    for (size_t i = 0; transaction.totalAmount < 0 && address.empty() && i < m_wallet->getTransactionTransferCount(id); ++i) {
      const WalletTransfer transfer = m_wallet->getTransactionTransfer(id, i);
      if (transfer.amount > 0 && transfer.type == WalletTransferType::USUAL && mine.count(transfer.address) == 0) {
        address = transfer.address;
      }
    }
    Json item = object();
    item.insert("time", number(transaction.timestamp));
    item.insert("output", Json(transaction.totalAmount < 0));
    item.insert("transactionHash", Common::podToHex(transaction.hash));
    item.insert("amount", Json(std::abs(transaction.totalAmount)));
    item.insert("fee", number(transaction.fee));
    const std::string paymentId = paymentIdOf(transaction.extra);
    item.insert("paymentId", paymentId == std::string(64, '0') ? std::string() : paymentId);
    item.insert("address", address);
    item.insert("blockIndex", number(transaction.blockHeight));
    item.insert("unlockTime", number(transaction.unlockTime));
    transfers.pushBack(std::move(item));
  }
  Json result = object();
  result.insert("transfers", std::move(transfers));
  return result;
}

Common::JsonValue WalletServer::oldGetPayments(const Parameters& parameters) {
  Crypto::Hash id;
  if (!Common::podFromHex(parameters.text("payment_id"), id)) {
    throw Refusal(OLD_WRONG_PAYMENT_ID, "Payment ID has invalid size");
  }
  Json payments = array();
  for (size_t i = 0; i < m_wallet->getTransactionCount(); ++i) {
    const WalletTransaction transaction = m_wallet->getTransaction(i);
    if (transaction.state != WalletTransactionState::SUCCEEDED || transaction.blockHeight == WALLET_UNCONFIRMED_TRANSACTION_HEIGHT || paymentIdOf(transaction.extra) != Common::podToHex(id)) {
      continue;
    }
    Json item = object();
    item.insert("tx_hash", Common::podToHex(transaction.hash));
    item.insert("amount", Json(transaction.totalAmount));
    item.insert("block_height", number(transaction.blockHeight));
    item.insert("unlock_time", number(transaction.unlockTime));
    payments.pushBack(std::move(item));
  }
  Json result = object();
  result.insert("payments", std::move(payments));
  return result;
}

Common::JsonValue WalletServer::oldGetMessages(const Parameters& parameters) {
  const size_t count = m_wallet->getTransactionCount();
  const uint64_t limit = parameters.number("tx_limit", std::numeric_limits<uint32_t>::max());
  Json found = array();
  for (size_t id = parameters.number("first_tx_id", 0); id < count && found.size() < limit; ++id) {
    const WalletTransaction transaction = m_wallet->getTransaction(id);
    if (transaction.messages.empty()) {
      continue;
    }
    Json messages = array();
    for (const std::string& message : transaction.messages) {
      // Older wallets put the text into the chain as it came in a request, with the escapes of JSON
      messages.pushBack(Common::jsonUnescape(message));
    }
    Json item = object();
    item.insert("tx_hash", Common::podToHex(transaction.hash));
    item.insert("tx_id", number(id));
    item.insert("block_height", number(transaction.blockHeight));
    item.insert("timestamp", number(transaction.timestamp));
    item.insert("messages", std::move(messages));
    found.pushBack(std::move(item));
  }
  Json result = object();
  result.insert("total_tx_count", number(count));
  result.insert("tx_messages", std::move(found));
  return result;
}

Common::JsonValue WalletServer::oldGetHeight(const Parameters&) {
  Json result = object();
  result.insert("height", number(m_wallet.node().getLastLocalBlockHeight()));
  return result;
}

}
