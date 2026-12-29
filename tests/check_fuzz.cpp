// Hostile input: good messages and requests are spoiled at random and given to a node. It may refuse, it must not fall or hang.
// ctest runs a short pass. A long one is started by hand, best of all built with a sanitizer: check_fuzz <rounds> <seed>
#include "check_coins.h"

#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <new>
#include <random>
#include <sstream>

#include "CryptoNoteProtocol/CryptoNoteProtocolHandler.h"
#include "HTTP/HttpParser.h"
#include "P2p/LevinProtocol.h"
#include "P2p/NetNode.h"
#include "Rpc/CoreRpcServerCommandsDefinitions.h"
#include "Rpc/RpcServer.h"
#include "Serialization/SerializationTools.h"
#include "System/Dispatcher.h"

// A few bytes must not make the node take a lot of memory
static size_t excess = 0;

void* operator new(size_t size) {
  if (size > 64 * 1024 * 1024) {
    excess = size;
    throw std::bad_alloc();
  }
  if (void* const memory = std::malloc(size == 0 ? 1 : size)) {
    return memory;
  }
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }

using namespace CryptoNote;
using namespace check;

namespace {

std::mt19937 generator;
size_t rounds = 400;

size_t random(size_t below) { return below == 0 ? 0 : generator() % below; }

std::string spoil(std::string data, const std::string& other) {
  static const char LOVELY[] = {0, 1, '\x7F', '\x80', '\xFF', '{', '[', '"', '-', '9'};
  for (size_t left = 1 + random(4); left > 0; --left) {
    const size_t place = random(data.size() + 1);
    const size_t length = std::min(data.size() - place, 1 + random(random(4) == 0 ? 200 : 8));
    switch (random(8)) {
    case 0:  // a bit
      if (place < data.size()) {
        data[place] = static_cast<char>(data[place] ^ 1 << random(8));
      }
      break;
    case 1:  // bytes that mean something
      for (size_t i = 0; i < length; ++i) {
        data[place + i] = LOVELY[random(sizeof LOVELY)];
      }
      break;
    case 2:
      data.erase(place, length);
      break;
    case 3:  // the same twice
      data.insert(place, data.substr(place, length));
      break;
    case 4:
      data.resize(place);
      break;
    case 5:  // a piece of another message
      data.insert(place, other.substr(random(other.size()), 1 + random(100)));
      break;
    case 6:  // a number that is too big
      data.replace(place, length, std::string(1 + random(9), '\xFF') + std::string(1, '\x7F'));
      break;
    default:
      data.insert(place, std::string(1 + random(5), static_cast<char>(generator())));
    }
  }
  return data;
}

struct Sample {
  std::string name;
  std::string data;
  std::function<void(const std::string&)> give;
};

// Every sample as it is, then spoiled
void torture(const std::vector<Sample>& samples) {
  for (const Sample& sample : samples) {
    size_t refused = 0;
    excess = 0;
    const auto started = std::chrono::steady_clock::now();
    for (size_t i = 0; i <= rounds; ++i) {
      try {
        sample.give(i == 0 ? sample.data : spoil(sample.data, samples[random(samples.size())].data));
      } catch (const std::exception&) {
        ++refused;
      }
    }
    const auto passed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    if (rounds > 1000) {
      std::cout << "    " << sample.name << ": " << rounds << " times, refused by an exception " << refused << ", " << passed << " ms" << std::endl;
    }
    // Something in it may be too slow for the size of the input
    CHECK(passed < static_cast<long long>(60000 + rounds * 100));
    if (excess != 0) {
      std::cout << "    " << sample.name << " wanted " << excess << " bytes at once" << std::endl;
    }
    CHECK(excess == 0);
  }
}

// A node with everything: its chain, a payment in the pool, a payment in a block
struct World {
  World() :
      node("fuzz"), protocol(node.currency, dispatcher, *node.node, nullptr, log()), server(dispatcher, protocol, log()),
      rpc(dispatcher, log(), *node.node, server, protocol) {
    node.node->set_cryptonote_protocol(&protocol);
    const std::vector<Coin> coins = enrich(node, alice);
    const uint64_t fee = node.currency.minimumFee();
    require(node.send(pay(alice, coins[0], alice.address, fee, {coins[1], coins[2]})).m_added_to_pool, "a payment is sent");
    paid = node.mine(alice.address);
    waiting = pay(alice, coins[3], alice.address, fee, {coins[4], coins[5]});
    fresh = pay(alice, coins[6], alice.address, fee, {coins[7]});
    require(node.send(waiting).m_added_to_pool, "a payment waits");
  }
  ~World() { node.node->set_cryptonote_protocol(nullptr); }

  void command(int id, const std::string& data, CryptoNoteConnectionContext context) {
    BinaryArray answer;
    bool handled = false;
    protocol.handleCommand(true, id, BinaryArray(data.begin(), data.end()), answer, context, handled);
  }

  void request(const std::string& url, const std::string& body) {
    HttpRequest request;
    request.setUrl(url);
    request.setBody(body);
    HttpResponse response;
    static_cast<HttpServer&>(rpc).processRequest(request, response);
  }

  bool isAlive() {
    const uint32_t height = node.height();
    node.mine(alice.address);
    return node.height() == height + 1;
  }

  System::Dispatcher dispatcher;
  AccountKeys alice = newAccount();
  Node node;
  CryptoNoteProtocolHandler protocol;
  NodeServer server;
  RpcServer rpc;
  block_complete_entry paid;
  Transaction waiting;
  Transaction fresh;
};

template <typename T>
std::string encoded(const T& value) {
  const BinaryArray data = LevinProtocol::encode(value);
  return std::string(data.begin(), data.end());
}

}  // namespace

TEST("messages of other nodes") {
  World world;
  Node& node = world.node;
  const Block tail = node.block(node.height() - 1);
  const Crypto::Hash tailId = node.tail();

  CryptoNoteConnectionContext normal;
  normal.m_state = CryptoNoteConnectionContext::state_normal;
  normal.m_remote_blockchain_height = node.height();
  CryptoNoteConnectionContext synchronizing = normal;
  synchronizing.m_state = CryptoNoteConnectionContext::state_synchronizing;

  difficulty_type difficulty = 0;
  Block next = node.next(world.alice.address, difficulty);
  require(prove(next, difficulty), "the proof of work is found");
  NOTIFY_NEW_BLOCK::request newBlock{};
  newBlock.b = node.entry(next);
  newBlock.current_blockchain_height = node.height() + 1;
  newBlock.hop = 1;
  NOTIFY_NEW_BLOCK::request oldBlock = newBlock;
  oldBlock.b = world.paid;

  NOTIFY_NEW_TRANSACTIONS::request transactions{{Common::asString(toBinaryArray(world.fresh)), Common::asString(toBinaryArray(world.waiting))}};
  NOTIFY_REQUEST_GET_OBJECTS::request wanted{};
  wanted.blocks = {tailId, tail.previousBlockHash};
  wanted.txs = tail.transactionHashes;
  NOTIFY_RESPONSE_GET_OBJECTS::request given{};
  given.blocks = {newBlock.b, world.paid};
  given.current_blockchain_height = node.height() + 1;
  CryptoNoteConnectionContext waiting = synchronizing;
  waiting.m_requests = {{get_block_hash(next), tailId}, {tailId}};
  NOTIFY_REQUEST_CHAIN::request chain{};
  chain.block_ids = node.node->buildSparseChain();
  NOTIFY_RESPONSE_CHAIN_ENTRY::request ids{};
  ids.start_height = node.height() - 2;
  ids.total_height = node.height() + 1;
  ids.m_block_ids = {tail.previousBlockHash, tailId, get_block_hash(next)};
  NOTIFY_REQUEST_TX_POOL::request pool{};
  pool.txs = {getObjectHash(world.waiting), getObjectHash(world.fresh)};

  const auto command = [&](int id, const CryptoNoteConnectionContext& context) {
    return [&world, id, context](const std::string& data) { world.command(id, data, context); };
  };
  torture({
    {"new block", encoded(newBlock), command(NOTIFY_NEW_BLOCK::ID, normal)},
    {"block with a payment", encoded(oldBlock), command(NOTIFY_NEW_BLOCK::ID, normal)},
    {"new transactions", encoded(transactions), command(NOTIFY_NEW_TRANSACTIONS::ID, normal)},
    {"wanted objects", encoded(wanted), command(NOTIFY_REQUEST_GET_OBJECTS::ID, normal)},
    {"given objects", encoded(given), command(NOTIFY_RESPONSE_GET_OBJECTS::ID, waiting)},
    {"wanted chain", encoded(chain), command(NOTIFY_REQUEST_CHAIN::ID, normal)},
    {"given chain", encoded(ids), command(NOTIFY_RESPONSE_CHAIN_ENTRY::ID, synchronizing)},
    {"pool", encoded(pool), command(NOTIFY_REQUEST_TX_POOL::ID, normal)},
  });
  CHECK(world.isAlive());
}

TEST("greetings of other nodes") {
  COMMAND_HANDSHAKE::request request{};
  request.node_data.peer_id = 5;
  COMMAND_HANDSHAKE::response response{};
  COMMAND_TIMED_SYNC::response sync{};
  const auto as = [](auto type) {
    return [type](const std::string& data) mutable { LevinProtocol::decode(BinaryArray(data.begin(), data.end()), type); };
  };
  torture({
    {"handshake", encoded(request), as(COMMAND_HANDSHAKE::request{})},
    {"answer to a handshake", encoded(response), as(COMMAND_HANDSHAKE::response{})},
    {"timed sync", encoded(sync), as(COMMAND_TIMED_SYNC::response{})},
  });
}

TEST("blocks and transactions by themselves") {
  World world;
  const auto block = [](const std::string& data) {
    Block block;
    if (fromBinaryArray(block, Common::asBinaryArray(data))) {
      Crypto::Hash hash;
      get_block_hash(block, hash);
      get_aux_block_header_hash(block, hash);
      toBinaryArray(block);
    }
  };
  const auto transaction = [&](const std::string& data) {
    tx_verification_context result{};
    world.node.node->handle_incoming_tx(Common::asBinaryArray(data), result, false);
    Transaction tx;
    if (fromBinaryArray(tx, Common::asBinaryArray(data))) {
      std::vector<TransactionExtraField> fields;
      parseTransactionExtra(tx.extra, fields);
      hasDuplicateRingMembers(tx);
      toBinaryArray(tx);
    }
  };
  torture({
    {"block", world.paid.block, block},
    {"transaction", Common::asString(toBinaryArray(world.fresh)), transaction},
  });
  CHECK(world.isAlive());
}

TEST("requests of wallets and explorers") {
  World world;
  Node& node = world.node;
  const std::string tail = Common::podToHex(node.tail());
  const std::string payment = Common::podToHex(getObjectHash(world.waiting));
  const auto to = [&](const std::string& url) { return [&world, url](const std::string& data) { world.request(url, data); }; };
  const auto json = [&](const std::string& method, const std::string& params) {
    return Sample{method, "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"" + method + "\",\"params\":" + params + "}", to("/json_rpc")};
  };

  COMMAND_RPC_GET_BLOCKS_FAST::request blocks{};
  blocks.block_ids = node.node->buildSparseChain();
  COMMAND_RPC_QUERY_BLOCKS::request query{};
  query.block_ids = blocks.block_ids;
  COMMAND_RPC_QUERY_BLOCKS_LITE::request lite{};
  lite.blockIds = blocks.block_ids;
  COMMAND_RPC_GET_TX_GLOBAL_OUTPUTS_INDEXES::request indexes{};
  indexes.txid = getObjectHash(node.block(1).baseTransaction);
  COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::request outputs{};
  outputs.amounts = {world.waiting.outputs[0].amount, 1000};
  outputs.outs_count = 3;
  COMMAND_RPC_GET_POOL_CHANGES::request changes{};
  changes.tailBlockId = node.tail();

  torture({
    {"getblocks.bin", storeToBinaryKeyValue(blocks), to("/getblocks.bin")},
    {"queryblocks.bin", storeToBinaryKeyValue(query), to("/queryblocks.bin")},
    {"queryblockslite.bin", storeToBinaryKeyValue(lite), to("/queryblockslite.bin")},
    {"get_o_indexes.bin", storeToBinaryKeyValue(indexes), to("/get_o_indexes.bin")},
    {"getrandom_outs.bin", storeToBinaryKeyValue(outputs), to("/getrandom_outs.bin")},
    {"get_pool_changes.bin", storeToBinaryKeyValue(changes), to("/get_pool_changes.bin")},
    {"get_pool_changes_lite.bin", storeToBinaryKeyValue(changes), to("/get_pool_changes_lite.bin")},
    {"gettransactions", "{\"txs_hashes\":[\"" + payment + "\"]}", to("/gettransactions")},
    {"sendrawtransaction", "{\"tx_as_hex\":\"" + Common::toHex(toBinaryArray(world.fresh)) + "\"}", to("/sendrawtransaction")},
    json("getblockcount", "{}"),
    json("getblockhash", "[1]"),
    json("getblocktemplate", "{\"wallet_address\":\"" + node.currency.accountAddressAsString(world.alice.address) + "\",\"reserve_size\":8}"),
    json("submitblock", "[\"" + Common::toHex(Common::asBinaryArray(world.paid.block)) + "\"]"),
    json("getlastblockheader", "{}"),
    json("getblockheaderbyhash", "{\"hash\":\"" + tail + "\"}"),
    json("getblockheaderbyheight", "{\"height\":2}"),
    json("blocks_list_json", "{\"height\":20}"),
    json("block_json", "{\"hash\":\"" + tail + "\"}"),
    json("transaction_json", "{\"hash\":\"" + payment + "\"}"),
    json("transactions_pool_json", "{}"),
  });
  CHECK(world.isAlive());
}

TEST("the words of HTTP") {
  const auto parse = [](const std::string& data) {
    std::istringstream stream(data);
    HttpRequest request;
    HttpParser().receiveRequest(stream, request);
  };
  const auto answer = [](const std::string& data) {
    std::istringstream stream(data);
    HttpResponse response;
    HttpParser().receiveResponse(stream, response);
  };
  torture({
    {"request", "POST /json_rpc HTTP/1.1\r\nHost: node\r\nContent-Length: 4\r\nAuthorization: Basic Zm9vYg==\r\n\r\nbody", parse},
    {"answer", "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nServer: node\r\n\r\nbody", answer},
  });
}

int main(int argc, char** argv) {
  rounds = argc > 1 ? std::stoul(argv[1]) : rounds;
  generator.seed(argc > 2 ? std::stoul(argv[2]) : 1);
  return check::run();
}
