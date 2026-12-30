// The wallet for programs: what it answers, what it refuses, what is on the disk by the time it answers.
#include "check_wallets.h"

#include <filesystem>
#include <fstream>

#include "Common/JsonValue.h"
#include "Common/StringTools.h"
#include "Wallet/OpenWallet.h"
#include "Wallet/WalletFiles.h"
#include "Wallet/WalletKeys.h"
#include "WalletRpc/WalletServer.h"

using namespace CryptoNote;
using namespace check;
using Common::JsonValue;

namespace {

const char* const PASSWORD = "secret";

struct Shop {
  explicit Shop(const std::string& name) : node(name), ready(node), proxy(*node.node, ready), folder(std::filesystem::temp_directory_path() / ("soldo-check-" + name + "-files")) {
    start(proxy);
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    path = (folder / "shop.wallet").string();
    NewWallet wallet;
    wallet.spendSecretKey = generateKeyPair().secretKey;
    wallet.viewSecretKey = viewKeyOf(wallet.spendSecretKey).secretKey;
    createWalletFile(node.currency, dispatcher, path, PASSWORD, wallet);
    open();
  }
  ~Shop() {
    server.reset();
    wallet.reset();
    proxy.shutdown();
    std::error_code ignore;
    std::filesystem::remove_all(folder, ignore);
  }

  void open() {
    server.reset();
    wallet = std::make_unique<OpenWallet>(dispatcher, node.currency, proxy);
    wallet->open(path, PASSWORD);
    server = std::make_unique<WalletServer>(dispatcher, node.currency, *wallet, check::log());
  }

  JsonValue ask(const std::string& method, const std::string& parameters = "{}") { return server->answer(R"({"jsonrpc":"2.0","id":7,"method":")" + method + R"(","params":)" + parameters + "}"); }
  JsonValue get(const std::string& method, const std::string& parameters = "{}") {
    const JsonValue answer = ask(method, parameters);
    if (!answer.contains("result")) {
      throw std::runtime_error(method + " " + parameters + ": " + answer.toString());
    }
    return answer("result");
  }
  int64_t refusal(const std::string& method, const std::string& parameters = "{}") {
    const JsonValue answer = ask(method, parameters);
    return answer.contains("error") && !answer.contains("result") ? answer("error")("code").getInteger() : 0;
  }

  // As if the program had been killed right now
  std::vector<std::string> addressesOnDisk() {
    const std::string copy = path + ".copy";
    std::filesystem::copy_file(path, copy, std::filesystem::copy_options::overwrite_existing);
    std::ifstream file(copy, std::ios::binary);
    WalletGreen other(dispatcher, node.currency, proxy);
    other.load(file, PASSWORD);
    std::vector<std::string> result;
    for (size_t i = 0; i < other.getAddressCount(); ++i) {
      result.push_back(other.getAddress(i));
    }
    other.shutdown();
    return result;
  }

  AccountPublicAddress read(const std::string& address) {
    AccountPublicAddress result;
    require(node.currency.parseAccountAddressString(address, result), "the address is right");
    return result;
  }

  Node node;
  Ready ready;
  InProcessNode proxy;
  System::Dispatcher dispatcher;
  std::filesystem::path folder;
  std::string path;
  std::unique_ptr<OpenWallet> wallet;
  std::unique_ptr<WalletServer> server;
};

std::string inQuotes(const std::string& text) { return '"' + text + '"'; }

}

TEST("an address is on the disk before it is told") {
  Shop shop("rpc-addresses");
  std::vector<std::string> expected{shop.get("getAddresses")("addresses")[0].getString()};
  expected.push_back(shop.get("createAddress", R"({"label":"Bob"})")("address").getString());
  const KeyPair imported = generateKeyPair();
  const std::string key = R"({"spendSecretKey":")" + Common::podToHex(imported.secretKey) + "\"}";
  expected.push_back(shop.get("createAddress", key)("address").getString());
  CHECK(shop.addressesOnDisk() == expected);

  // The same key again, no key at all
  CHECK(shop.refusal("createAddress", key) == -32000);
  CHECK(shop.refusal("createAddress", R"({"spendSecretKey":"not a key"})") == -32602);
  CHECK(shop.refusal("createAddress", R"({"spendPublicKey":")" + std::string(64, 'f') + "\"}") == -32602);
  CHECK(shop.addressesOnDisk() == expected);

  // It could not be written, so there is no such address
  std::filesystem::create_directory(shop.path + ".new");
  CHECK(shop.refusal("createAddress") == -32000);
  CHECK(shop.get("getAddresses")("addresses").size() == 3);
  std::filesystem::remove(shop.path + ".new");

  const JsonValue details = shop.get("getAddresses", R"({"details":true})")("details");
  CHECK(details.size() == 3 && details[1]("label").getString() == "Bob" && details[1]("number").getInteger() == 1 && details[2]("number").isNil());

  shop.get("deleteAddress", "{\"address\":" + inQuotes(expected[2]) + "}");
  expected.pop_back();
  CHECK(shop.addressesOnDisk() == expected);
}

TEST("two programs do not work with one file") {
  Shop shop("rpc-twice");
  OpenWallet second(shop.dispatcher, shop.node.currency, shop.proxy);
  CHECK(check::throws([&] { second.open(shop.path, PASSWORD); }));
  shop.server.reset();
  shop.wallet->close();
  CHECK(check::throws([&] { second.open(shop.path, "another"); }));
  second.open(shop.path, PASSWORD);
  second.close();
  CHECK(!std::filesystem::exists(shop.path + ".lock"));
}

TEST("a payment comes, is counted, and goes on with a comment") {
  Shop shop("rpc-payments");
  Node& node = shop.node;
  const std::string first = shop.get("getAddresses")("addresses")[0].getString();
  const std::string second = shop.get("createAddress")("address").getString();
  const AccountKeys customer = newAccount();
  const std::vector<Coin> coins = enrich(node, customer);
  const Transaction payment = pay(customer, coins[0], shop.read(second), node.currency.minimumFee());
  const std::string hash = Common::podToHex(getObjectHash(payment));
  const uint64_t amount = coins[0].amount - node.currency.minimumFee();
  const uint32_t before = node.height();
  CHECK(node.send(payment).m_added_to_pool);

  const auto confirmations = [&]() -> int64_t {
    const JsonValue answer = shop.ask("getTransaction", "{\"transactionHash\":" + inQuotes(hash) + "}");
    return answer.contains("result") ? answer("result")("transaction")("confirmations").getInteger() : -1;
  };
  CHECK(settle(shop.dispatcher, [&] { return confirmations() == 0; }));
  CHECK(shop.get("getUnconfirmedTransactionHashes")("transactionHashes")[0].getString() == hash);
  node.mine(customer.address);
  CHECK(settle(shop.dispatcher, [&] { return confirmations() == 1; }));
  node.mine(customer.address, UNLOCK);
  CHECK(settle(shop.dispatcher, [&] { return confirmations() == UNLOCK + 1; }));
  CHECK(shop.get("getBalance", "{\"address\":" + inQuotes(second) + "}")("availableBalance").getInteger() == static_cast<int64_t>(amount));
  CHECK(shop.get("getBalance", "{\"address\":" + inQuotes(first) + "}")("availableBalance").getInteger() == 0);
  CHECK(shop.refusal("getBalance", "{\"address\":" + inQuotes(node.currency.accountAddressAsString(customer.address)) + "}") == -32000);

  // By address and by place
  const std::string blocks = "\"firstBlockIndex\":" + std::to_string(before) + ",\"blockCount\":3";
  const JsonValue found = shop.get("getTransactions", "{" + blocks + ",\"addresses\":[" + inQuotes(second) + "]}")("items");
  size_t count = 0;
  for (size_t i = 0; i < found.size(); ++i) {
    count += found[i]("transactions").size();
  }
  CHECK(count == 1);
  const JsonValue nothing = shop.get("getTransactionHashes", "{" + blocks + ",\"addresses\":[" + inQuotes(first) + "]}")("items");
  for (size_t i = 0; i < nothing.size(); ++i) {
    CHECK(nothing[i]("transactionHashes").size() == 0);
  }

  // On to somebody else
  const AccountKeys friendKeys = newAccount();
  WalletGreen somebody(shop.dispatcher, node.currency, shop.proxy);
  somebody.initializeWithViewKey(friendKeys.viewSecretKey, "f");
  const std::string to = somebody.createAddress_WG(friendKeys.spendSecretKey);
  const std::string transfers = "\"transfers\":[{\"address\":" + inQuotes(to) + ",\"amount\":" + std::to_string(amount / 2) + "}]";
  CHECK(shop.refusal("sendTransaction", "{" + transfers + ",\"anonimity\":0}") == -32602);
  CHECK(shop.refusal("sendTransaction", "{" + transfers + ",\"anonymity\":0,\"fee\":0}") == -32602);
  CHECK(shop.refusal("sendTransaction", "{" + transfers + ",\"anonymity\":0,\"fee\":1000,\"ttl\":600}") == -32602);
  CHECK(shop.refusal("sendTransaction", "{" + transfers + ",\"anonymity\":0,\"addresses\":[" + inQuotes(first) + "]}") == -32000);
  CHECK(shop.refusal("sendTransaction", R"({"transfers":[],"anonymity":0})") == -32602);
  CHECK(node.pool() == 0);

  const JsonValue sent = shop.get("sendTransaction", "{" + transfers + ",\"anonymity\":0,\"comment\":\"two \\\"lines\\\"\\nhere\"}");
  CHECK(node.pool() == 1 && !sent.contains("warning") && sent("fee").getInteger() >= static_cast<int64_t>(node.currency.minimumFee()));
  CHECK(settle(shop.dispatcher, [&] { return somebody.getTransactionCount() == 1; }));
  CHECK((somebody.getTransaction(0).messages == std::vector<std::string>{"two \"lines\"\nhere"}));
  const auto comment = [&] {
    const JsonValue told = shop.get("getTransaction", "{\"transactionHash\":" + inQuotes(sent("transactionHash").getString()) + "}")("transaction")("comments");
    return told.size() == 1 ? told[0].getString() : std::string();
  };
  CHECK(comment() == "two \"lines\"\nhere");

  // Looking through the chain again does not lose what the chain does not know
  node.mine(customer.address, UNLOCK + 1);
  CHECK(settle(shop.dispatcher, [&] { return shop.get("getStatus")("blockCount").getInteger() == node.height(); }));
  const int64_t money = shop.get("getBalance")("availableBalance").getInteger();
  shop.get("reset");
  CHECK(settle(shop.dispatcher, [&] { return shop.get("getStatus")("blockCount").getInteger() == node.height() && shop.get("getBalance")("availableBalance").getInteger() == money; }));
  CHECK(comment() == "two \"lines\"\nhere");

  // A payment that is made now and sent later, or never
  const std::string half = "{\"transfers\":[{\"address\":" + inQuotes(to) + ",\"amount\":" + std::to_string(amount / 10) + "}],\"anonymity\":0}";
  const std::string never = shop.get("createDelayedTransaction", half)("transactionHash").getString();
  CHECK(node.pool() == 0 && shop.get("getDelayedTransactionHashes")("transactionHashes")[0].getString() == never);
  shop.get("deleteDelayedTransaction", "{\"transactionHash\":" + inQuotes(never) + "}");
  CHECK(shop.refusal("sendDelayedTransaction", "{\"transactionHash\":" + inQuotes(never) + "}") == -32000);
  const std::string later = shop.get("createDelayedTransaction", half)("transactionHash").getString();
  shop.get("sendDelayedTransaction", "{\"transactionHash\":" + inQuotes(later) + "}");
  CHECK(node.pool() == 1);
  node.mine(customer.address, UNLOCK + 1);
  CHECK(settle(shop.dispatcher, [&] { return shop.get("getStatus")("blockCount").getInteger() == node.height(); }));

  // The payment has gone out, so it is no failure if the file cannot be written
  std::filesystem::create_directory(shop.path + ".new");
  CHECK(shop.get("sendTransaction", half).contains("warning"));
  CHECK(node.pool() == 1);
  std::filesystem::remove(shop.path + ".new");
  somebody.shutdown();
}

TEST("small coins are joined for nothing") {
  Shop shop("rpc-optimize");
  AccountKeys owner;
  owner.address = shop.read(shop.get("getAddresses")("addresses")[0].getString());
  owner.spendSecretKey = (*shop.wallet)->getAddressSpendKey(0).secretKey;
  owner.viewSecretKey = (*shop.wallet)->getViewKey().secretKey;
  const auto isRead = [&] { return shop.get("getStatus")("blockCount").getInteger() == shop.node.height(); };
  // Coins of one digit, others are not joined
  const AccountKeys customer = newAccount();
  const Coin big = enrich(shop.node, customer)[0];
  const std::vector<TransactionDestinationEntry> parts(PARTS, {1000000000, owner.address});
  require(big.amount > PARTS * parts[0].amount, "the coin is big enough");
  CHECK(shop.node.send(spend(customer, big, parts)).m_added_to_pool);
  shop.node.mine(newAccount().address, UNLOCK + 1);
  CHECK(settle(shop.dispatcher, isRead));
  const int64_t money = shop.get("getBalance")("availableBalance").getInteger();
  CHECK(money == static_cast<int64_t>(PARTS * parts[0].amount) && shop.get("getBalance")("lockedAmount").getInteger() == 0);

  const JsonValue answer = shop.get("optimize", R"({"anonymity":0,"count":1})");
  CHECK(answer("transactionHashes").size() == 1 && shop.node.pool() == 1);
  shop.node.mine(newAccount().address, UNLOCK + 1);
  CHECK(settle(shop.dispatcher, isRead));
  CHECK(shop.get("getBalance")("availableBalance").getInteger() == money);
  const JsonValue after = shop.get("optimize", R"({"anonymity":0,"count":1})");
  CHECK(after("transactionHashes").size() == 0 && after("coinCount").getInteger() < static_cast<int64_t>(PARTS / 2));
  CHECK(shop.refusal("optimize", R"({"count":0})") == -32602);
}

// Letter for letter as sldw of build 783 answered: people have scripts that move their money
TEST("scripts written for the old wallet go on working") {
  Shop shop("rpc-scripts");
  Node& node = shop.node;
  const std::string mine = shop.get("getAddresses")("addresses")[0].getString();
  const AccountKeys customer = newAccount();
  const std::string to = node.currency.accountAddressAsString(customer.address);
  const Coin coin = enrich(node, customer)[0];
  CHECK(node.send(pay(customer, coin, shop.read(mine), node.currency.minimumFee())).m_added_to_pool);
  node.mine(customer.address, UNLOCK + 1);
  const int64_t money = static_cast<int64_t>(coin.amount - node.currency.minimumFee());
  const auto isRead = [&] { return shop.get("getStatus")("blockCount").getInteger() == node.height(); };
  CHECK(settle(shop.dispatcher, isRead));
  const std::string sum = std::to_string(money);
  CHECK(shop.get("getbalance").toString() == "{\"available_balance\":" + sum + ",\"balance\":" + sum + ",\"locked_amount\":0,\"unlocked_balance\":" + sum + "}");
  // An empty list is an empty object of PHP, other names were passed by, and nobody looked at the path
  CHECK(shop.ask("getbalance", "[]").contains("result") && shop.ask("getbalance", "{\"account\":1}").contains("result"));
  CHECK(shop.get("get_height").toString() == "{\"height\":" + std::to_string(node.height() - 1) + "}");

  const std::string id(64, 'a');
  const std::string payment = "{\"destinations\":[{\"amount\":10000000,\"address\":" + inQuotes(to) + ",\"message\":\"for you\"}],\"fee\":10000,\"mixin\":0,\"unlock_time\":0,\"payment_id\":" + inQuotes(id) + "}";
  const JsonValue sent = shop.get("transfer", payment);
  CHECK(node.pool() == 1 && sent.getObject().size() == 1 && sent("tx_hash").getString().size() == 64);
  // Only what is in a block was listed
  CHECK(shop.get("get_transfers")("transfers").size() == 1 && shop.get("get_payments", "{\"payment_id\":" + inQuotes(id) + "}")("payments").size() == 0);
  node.mine(customer.address);
  CHECK(settle(shop.dispatcher, isRead));
  const JsonValue came = shop.get("get_transfers")("transfers")[0];
  const JsonValue went = shop.get("get_transfers")("transfers")[1];
  CHECK(!came("output").getBool() && came("amount").getInteger() == money && came("address").getString().empty());
  CHECK(went("output").getBool() && went("address").getString() == to && went("paymentId").getString() == id && went("transactionHash").getString() == sent("tx_hash").getString());
  CHECK(went("amount").getInteger() == 10000000 + went("fee").getInteger() && went("fee").getInteger() >= 10000);
  CHECK(shop.get("get_payments", "{\"payment_id\":" + inQuotes(id) + "}")("payments")[0]("tx_hash").getString() == sent("tx_hash").getString());
  const JsonValue messages = shop.get("get_messages");
  CHECK(messages("total_tx_count").getInteger() == 2 && messages("tx_messages").size() == 1 && messages("tx_messages")[0]("messages")[0].getString() == "for you");
  CHECK(shop.get("get_messages", "{\"first_tx_id\":2,\"tx_limit\":5}")("tx_messages").size() == 0);
  CHECK(shop.get("store").getObject().empty());

  // The codes of the refusals are those of then, and nothing goes out
  CHECK(shop.refusal("transfer", "{\"destinations\":[{\"amount\":1,\"address\":\"bad\"}],\"fee\":10000,\"mixin\":0}") == -4);
  CHECK(shop.refusal("transfer", "{\"destinations\":[],\"fee\":10000,\"mixin\":0}") == -4);
  CHECK(shop.refusal("transfer", "{\"destinations\":[{\"amount\":" + std::to_string(money * 2) + ",\"address\":" + inQuotes(to) + "}],\"fee\":10000,\"mixin\":0}") == -4);
  CHECK(shop.refusal("transfer", "{\"destinations\":[{\"amount\":-5,\"address\":" + inQuotes(to) + "}],\"fee\":10000,\"mixin\":0}") == -4);
  CHECK(shop.refusal("transfer", "{\"destinations\":[{\"amount\":1,\"address\":" + inQuotes(to) + "}],\"fee\":10000,\"mixin\":0,\"payment_id\":\"12\"}") == -5);
  CHECK(shop.refusal("get_payments", "{\"payment_id\":\"12\"}") == -5);
  CHECK(node.pool() == 0);
}

TEST("nonsense is refused and hurts nobody") {
  Shop shop("rpc-nonsense");
  const auto code = [&](const std::string& request) {
    const JsonValue answer = shop.server->answer(request);
    return answer.contains("error") ? answer("error")("code").getInteger() : 0;
  };
  for (const char* const text : {"", "{", "hello", "[", "\"", "{\"method\":", "{\"method\":\"getStatus\"", "\xff\xfe"}) {
    CHECK(code(text) == -32700);
  }
  for (const char* const text : {"[]", "1", "null", "{}", "{\"method\":5}", "{\"method\":null}"}) {
    CHECK(code(text) == -32600);
  }
  CHECK(code("{\"method\":\"getSpendKeys\"}") == -32601);
  CHECK(code("{\"method\":\"getStatus\",\"params\":[1]}") == -32602);
  CHECK(code("{\"method\":\"getStatus\",\"params\":{\"x\":1}}") == -32602);
  CHECK(code("{\"method\":\"getStatus\"}") == 0);
  CHECK(code("{\"method\":\"getStatus\",\"params\":null}") == 0);
  CHECK(shop.refusal("getBlockHashes", R"({"firstBlockIndex":-1,"blockCount":1})") == -32602);
  CHECK(shop.refusal("getBlockHashes", R"({"firstBlockIndex":0,"blockCount":"1"})") == -32602);
  CHECK(shop.refusal("getBlockHashes", R"({"firstBlockIndex":0})") == -32602);
  CHECK(shop.get("getBlockHashes", R"({"firstBlockIndex":4000000000,"blockCount":4294967295})")("blockHashes").size() == 0);
  CHECK(shop.refusal("getTransactions", R"({"firstBlockIndex":0,"blockCount":1,"addresses":"x"})") == -32602);
  CHECK(shop.refusal("getTransactions", R"({"firstBlockIndex":0,"blockCount":1,"addresses":["x"]})") == -32602);
  CHECK(shop.refusal("getTransactions", R"({"blockCount":1})") == -32602);
  CHECK(shop.refusal("getTransaction", R"({"transactionHash":"12"})") == -32602);
  CHECK(shop.refusal("getTransaction", "{\"transactionHash\":" + inQuotes(std::string(64, '0')) + "}") == -32000);
  CHECK(shop.refusal("sendTransaction", R"({"transfers":[5]})") == -32602);
  CHECK(shop.refusal("sendTransaction", R"({"transfers":[{"address":"x","amount":1}]})") == -32602);
  CHECK(!shop.get("validateAddress", R"({"address":"x"})")("isValid").getBool());

  // Deeper than any stack
  CHECK(code(std::string(200000, '[')) == -32700);
  std::string deep;
  for (int i = 0; i < 100000; ++i) {
    deep += "{\"a\":";
  }
  CHECK(code(deep) == -32700);
}

int main() { return check::run(); }
