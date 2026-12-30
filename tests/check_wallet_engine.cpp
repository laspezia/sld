// The wallet with many addresses: letters, a row of addresses from one key, old files, saving at any moment, long histories.
#include "check_wallets.h"

#include <filesystem>
#include <fstream>
#include <sstream>

#include "Common/StdOutputStream.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/Account.h"
#include "CryptoNoteCore/TransactionApi.h"
#include "CryptoNoteCore/TransactionExtra.h"
#include "HardwareKey/HardwareKey.h"
#include "Serialization/BinaryOutputStreamSerializer.h"
#include "Transfers/BlockchainSynchronizer.h"
#include "Serialization/SerializationTools.h"
#include "Wallet/OpenWallet.h"
#include "Wallet/WalletFiles.h"
#include "Wallet/WalletGreen.h"
#include "Wallet/WalletKeys.h"

using namespace CryptoNote;
using namespace check;

namespace {

const char* const SPEND = "d774cf535aaa3337184971a1a06e680eeae19bb9fa488db504597aa45f0d2d07";

// Written by the code of build 782 with the password "old password". The money is on a chain that is gone, the keys and the history are what matters.
const char* const FILE_OF_SLDW =
  "0245f21916a60d2bf7c20536eba9d18d9c48d5a34b8e11de8f2da095f2026846eb32294ca9417d68e2f6fbba19a40d432066e8b34c1d22a24850b1b515770c4226ba6855b7e2"
  "cf439e45f267237d693a6c36bf3bda06c38a85efc559628e9cd16c51967084483e2001f2a82c8d6b554a90c182befed805e2b8c19ecb7d85f836ba516d76bd34429f1f9be92e"
  "a122cde9b27fb3466b498ebdaef6f6fe2eddd68fcf0497901b79f9217e6a8ec87d63147909f742648f4482278c36f14e7daf1535daabc07177d83ba8ad727dd1ac3bf60eacbc"
  "e2574470bd4bf6f22ec2e8a2119a783d04cba7c24d11f4ed9bec2b95a4e4d55e9370b866acce84121572c3ddfd8e29bd862a8e597b3be5f7290f92898de5bd825b07e6ede632"
  "827d817564035812da172552b89a72d309c951613fc6a159fa7c464d3a848ea90860385568b1d142e25ed80f6c93b05a11b910c663786894d728674eda3bc4a700ec7cee29cd"
  "75b0856b0d59557c58f69043a121696a439e180ca0701f5b48f787aee88480587b4dd02ecce97df8fc1733f4033ceb3d7d83766f42ec7cecc4ab7522e96189d24f5c55b1b812"
  "4edbf46829fc4db731e3690b08bccc785633f17e23d24ed6a6fe2c7da2b3e1841f23af04adccf9c4809eeddd18ee4a96fc95a5a0e6e684976cf5b65b7f4fcbc3efe4113cf3a5"
  "a1cb7e60fe7249270a177bc116dcaee138371b1fcc230b9d86402ce6d18efb3d11ac8dc3fc137beb774604bf39914c485984f042ff3bf85efcd05d90e59a155440ef1876042c"
  "e142339ed7ff304ad2a161430263e4ee7f91dad5912813dffd4827788e19c2a5d4b36d49d1c152fc9bc83ae1c9f4d8d2fa42ad8f2c3d35c06e82f2e006fc6c2bc5f00cf72feb"
  "8c2ff41c73793e562c9dc2aa8ba2a56a2a334686ac51995a6c4da9900977120443d4876d4b4a5b939794a677ffec7358682885a3c9d40bf817c742c429a059259179681be305"
  "a3a7d1b2450f2e6196fd89ad312f16fad0";
const char* const FILE_OF_SLDP =
  "05a48b4c6ffc8a2c6f2048675842c52bf0344019400432fb9bac32db073122ecaedfc89654df7a5915362010edd354632456dcddbad6da20d2afe55fca32b0fdebb396125776"
  "126a4f83e101f44763e1fc4c1d3c9d05d1cdccbca80c955978a80fe6cdf335aeffff8bd4b0bb9e4cd2b1d07c9cf32b71e7ae8962b129d21ec8785633600d9456a3784d6d1ea1"
  "059d8b50bfc2fc721a4773ed9618a4a21ccc52faa340bdf2d4a67f0300699bff7753000182156780dee0574d144169f7ad8fbdc2fd0fc88eb87cab1c63783a64532e1c08fd27"
  "77a0566f40c257978be01c012c01d301bf53f4b789a3e874f5ddc62dc2328c99ca0643e54da57aeeccf6ebf2d9876b02a55e7af7d15800391b77f61be884c01c8a49815afad6"
  "32447ab827e372b7b3639bb8ce0e885f5c35ff33abcd00a0dc27a008ce46c1538fb3b79eb1978802e363ec585b1c19191e8df18251cc96d659503a2adca2c68653fc79225fbd"
  "74edf7d61f7ef073c3e2d6efe923281ac002a177eb4c6313f33771d67862946941f100b5ed1534f5ee37b840a15a3fe2ecfd27df0a46608d94c3078ee43146c13cb119ca44dc"
  "ea467284472ba2d36c2241b74e62eef966c5b312596877a39b052fb37630a16e1d5b82592dabb0a3e086e843388fe459477b13a4075824ed9e9465027f9741d9009d6e902f8b"
  "6b55ff348e28209d99a8b7160c68ad93ec76776a955017962d46771df5e95ce9fe9b32946fc860f94ac8b01cfc4f995d15a29c2b3b166cf6b6272ff00e2593191a3cd02c70d8"
  "796f7e1cf04d15017624bf8a57226c847a8b4580fd6c80a95c23c709b8b79f6e27457279e201480132686d1caf860f3d1370f19fafa4d203b7bc08334238f99997bd429b6256"
  "5488493ed4761cb3c42ef57778cada6d863ab5c4f3e719080e1d9e85820293febb268a0bf98fc9cf0d16382f81aa4a37a8c3532b1b2f30f8d8c6e4036973798071f59e37b8dc"
  "267e8a09554d01526673e147b11135e78e59eb8907dc5528413ad2fad84807cf434bb574f315cd59c6dc66a50601d6c6adbf82516824de11472b488b1ac518407d6c7f45dea2"
  "cd04b1966d409da6154203f8b33c37e6c37f3b44b46e7d5d905a9788a381745025ed6df87cf0e396fd01e56b9553da3903a0e756dcab006e91dab2d73432631c5e3e0244545b"
  "dfa33ccd2199be62f857203b7201530c6748645437692c0b36f2e1718b568c9726c689a1b41cf81604435590a93333e29fb3f6fb29bebc7db8337b5aedd13e561892a678f925"
  "ebde6f2862c599ad7f8ff1016e683089fa9157d3a1971645306fbd50dde2e696ef5de22fee9268e882cd2c3956f4a19bea38af98fb367a490a98e2f6bfe23e7bd88e3a6a3952"
  "ff1ad3ed47604f882a4bdd4c3eb84505943479df33a1b96029c4fa9f3e1f91be2629d8d90365c41278605829acee4afb010b66e14ae311fd96fb10fa2f88238abcdb842208c7"
  "a8473f7742791efe943a0fb8861bb35651f1dfc36b58adc40c2e2c2f2457a4dcca4ba93910a4611cafcefa41e6ddda61b0a07a9abb37bd21ef5eac42709dd54432aa9aa1c703"
  "3a179ace17feac167b7947ccdf013c6bdf8494e29c8833bd2912bdb7ef122d18b77d37615046be36e59615df35fb6a8040addbc980aa38aef30d004bbe24737f293e78b9b790"
  "eb57c3fb03df63b190a172d128ebe2f57eded1e7e659ebe1606a41d192a12d04555a4389d99df6169e515aede9a759bdabbf4b616401bd67ede8507e01777e99b01c29314d8c"
  "d03b63f77a8f0696d79367931d01e632a34c7e76be4dc2157b16bb8f159458e886ea3e676bd30f29d486cfe1af7acc914a15c56e5cabb3190dc158fb1ec60d1ee0ef17ff87a7"
  "7bbf3f334809c8c068da8dcc39908b3dd6a1dd";
const char* const OLD_STRANGER = "LcQLodWmTDEZ6vB6SFsweaeE837YE6jFkK4aE18YymetiJR3mLKsGd82SPQJ6cPX9LQ9c3MhPKYpYX22fMSCQiCdSQgiRcv";
const char* const OLD_SECOND = "LbR43u6VeTd9KXWjRXcJGSG2bVKHkc1bAeXc88YWY28UPMMTiNDMpwE1cvfjspGasBKgfD9Yu8Vta2oN4KRgJRUgGRQKpVF";
const char* const OLD_SECOND_KEY = "a997dae7cb3fd8f0a53d0778d6ec59d5bc1b3c4dc084eb057d8ede775ebcd303";

Crypto::SecretKey secret(const char* text) {
  Crypto::SecretKey key;
  require(Common::podFromHex(text, key), "the sample key is right");
  return key;
}

std::string binary(const char* hex) { return Common::asString(Common::fromHex(hex)); }

AccountKeys accountOf(const Crypto::SecretKey& spend) {
  AccountKeys keys;
  keys.spendSecretKey = spend;
  const KeyPair view = viewKeyOf(spend);
  keys.viewSecretKey = view.secretKey;
  keys.address.viewPublicKey = view.publicKey;
  Crypto::secret_key_to_public_key(spend, keys.address.spendPublicKey);
  return keys;
}

struct World {
  explicit World(const std::string& name) : node(name), ready(node), proxy(*node.node, ready) { start(proxy); }
  ~World() { proxy.shutdown(); }

  std::string text(const AccountPublicAddress& address) { return node.currency.accountAddressAsString(address); }
  AccountPublicAddress address(const std::string& text) {
    AccountPublicAddress result;
    require(node.currency.parseAccountAddressString(text, result), "the address is right");
    return result;
  }
  uint64_t money(const WalletGreen& wallet) { return wallet.getActualBalance() + wallet.getPendingBalance(); }

  Node node;
  Ready ready;
  InProcessNode proxy;
  System::Dispatcher dispatcher;
};

void make(WalletGreen& wallet, const AccountKeys& keys, const std::string& password = "p") {
  wallet.initializeWithViewKey(keys.viewSecretKey, password);
  wallet.createAddress_WG(keys.spendSecretKey);
}

std::string save(WalletGreen& wallet, bool withCache = true) {
  std::stringstream file;
  wallet.save_711WG(file, true, withCache);
  return file.str();
}

void open(WalletGreen& wallet, const std::string& data, const std::string& password = "p") {
  std::stringstream file(data);
  wallet.load(file, password);
}

}

TEST("the keys of many wallets and of many addresses never change") {
  const Crypto::SecretKey seed = secret(SPEND);
  CHECK(walletKeyOfSeed(seed, 0) == seed);
  const Crypto::SecretKey second = walletKeyOfSeed(seed, 1);
  CHECK(Common::podToHex(second) == "cbdf0b4abf7b19df1b33a21382d1917ef69cd626c004e63a9c23c92dbe403809");
  CHECK(Common::podToHex(walletKeyOfSeed(seed, 1000)) == "cea07b43a96a68d47fec992fbe0a61e4cb8a274b020d78d00d575e6a2c606007");

  const AccountKeys keys = accountOf(seed);
  CHECK(Common::podToHex(keys.viewSecretKey) == "25851dca9de6c2ff7bd55fce416c9f954640cda745ea19ec4a0940b849790e0b");
  CHECK(Common::podToHex(addressSecretKey(seed, keys.viewSecretKey, 1)) == "9cec989f8ef1328f3bedef760cf1766ee1593c92b52f3b8c693fadb183df8501");
  CHECK(Common::podToHex(addressSecretKey(seed, keys.viewSecretKey, 777)) == "f1ed371c040c4b8d2af88ac62b8c4c61c7c8be651b1211e7c4db7dd8a756ac05");
  for (const uint32_t number : {0u, 1u, 2u, 777u, 1000000u}) {
    // Made without the key that spends, it is the same address
    Crypto::PublicKey expected;
    CHECK(Crypto::secret_key_to_public_key(addressSecretKey(seed, keys.viewSecretKey, number), expected));
    CHECK(addressPublicKey(keys.address.spendPublicKey, keys.viewSecretKey, number) == expected);
  }
}

TEST("files of sldw and sldp of build 782 are read, the history and the letters too") {
  World world("old-files");
  {
    WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
    CHECK(check::throws([&] { WalletGreen other(world.dispatcher, world.node.currency, world.proxy); open(other, binary(FILE_OF_SLDW), "another"); }));
    open(wallet, binary(FILE_OF_SLDW), "old password");
    CHECK(wallet.loadedVersion() == 2 && wallet.getAddressCount() == 1 && wallet.getAddressSpendKey(0).secretKey == secret(SPEND));
    CHECK(wallet.getTransactionCount() == 4);
    const size_t last = wallet.getTransactionCount() - 1;
    const WalletTransaction sent = wallet.getTransaction(last);
    CHECK(sent.totalAmount == -5010000000 && sent.fee == 10000000);
    CHECK(sent.messages == std::vector<std::string>{"a letter of old"});
    CHECK(wallet.getTransactionTransferCount(last) == 1 && wallet.getTransactionTransfer(last, 0).address == OLD_STRANGER);

    // In the new form it is all the same
    const std::string file = save(wallet, false);
    WalletGreen again(world.dispatcher, world.node.currency, world.proxy);
    open(again, file, "old password");
    CHECK(again.loadedVersion() == 6 && again.getAddress(0) == wallet.getAddress(0));
    CHECK(again.getTransaction(last).messages == sent.messages && again.getTransactionTransfer(last, 0).address == OLD_STRANGER);
    // There are no such payments on this chain
    CHECK(settle(world.dispatcher, [&] { return again.getTransaction(last).state == WalletTransactionState::CANCELLED; }));
    CHECK(world.money(again) == 0);
  }
  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  open(wallet, binary(FILE_OF_SLDP), "old password");
  CHECK(wallet.loadedVersion() == 5 && wallet.getAddressCount() == 2);
  CHECK(wallet.getAddress(1) == OLD_SECOND && wallet.getAddressSpendKey(1).secretKey == secret(OLD_SECOND_KEY));
  CHECK(wallet.getAddressNumber(0) == 0 && wallet.getAddressNumber(1) == WALLET_FOREIGN_ADDRESS);
  // The row begins with the first address, whatever else there is
  const std::string next = wallet.createNextAddress();
  CHECK(next == world.text({addressPublicKey(wallet.getAddressSpendKey(0).publicKey, wallet.getViewKey().secretKey, 1), wallet.getViewKey().publicKey}));
}

TEST("the file keeps names and contacts, a wrong password and damage are noticed") {
  World world("notes");
  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  make(wallet, accountOf(generateKeyPair().secretKey));
  wallet.createNextAddress();
  wallet.setAddressLabel(1, "for the shop");
  wallet.notes().account = 7;
  wallet.notes().contacts = {{"Bob", OLD_STRANGER, std::string(64, 'a')}, {"\xD0\x9C\xD0\xB0\xD0\xBC\xD0\xB0", OLD_SECOND, ""}};
  const std::string first = save(wallet);
  const std::string second = save(wallet);
  CHECK(first != second);
  {
    WalletGreen again(world.dispatcher, world.node.currency, world.proxy);
    open(again, second);
    CHECK(again.getAddressCount() == 2 && again.getAddressLabel(1) == "for the shop" && again.getAddressLabel(0).empty() && again.getAddressNumber(1) == 1);
    CHECK(again.notes().account == 7 && again.notes().nextAddress == 2 && again.notes().contacts.size() == 2);
    CHECK(again.notes().contacts[0].name == "Bob" && again.notes().contacts[0].paymentId.size() == 64 && again.notes().contacts[1].address == OLD_SECOND);
  }
  wallet.changePassword("p", "q");
  const std::string changed = save(wallet);
  const auto isRefused = [&](const std::string& file, const std::string& password) {
    WalletGreen other(world.dispatcher, world.node.currency, world.proxy);
    return check::throws([&] { open(other, file, password); });
  };
  CHECK(isRefused(changed, "p") && !isRefused(changed, "q") && isRefused(second, "q"));
  // The memory for the password is asked for by the file, and the file may be anybody's
  std::string greedy = second;
  for (size_t i = 33; i < 38; ++i) {
    greedy[i] = '\xff';
  }
  CHECK(isRefused(greedy, "p"));
  CHECK(isRefused(second.substr(0, 100), "p"));
}

TEST("letters go both ways and outlive everything") {
  World world("letters");
  const AccountKeys aliceKeys = accountOf(generateKeyPair().secretKey);
  const AccountKeys bobKeys = accountOf(generateKeyPair().secretKey);
  WalletGreen alice(world.dispatcher, world.node.currency, world.proxy);
  WalletGreen bob(world.dispatcher, world.node.currency, world.proxy);
  make(alice, aliceKeys);
  make(bob, bobKeys);
  const std::string shop = bob.createNextAddress();
  enrich(world.node, aliceKeys);
  CHECK(settle(world.dispatcher, [&] { return alice.getActualBalance() > 0; }));

  TransactionParameters parameters;
  parameters.destinations = {{bob.getAddress(0), 5000000000}, {shop, 7000000000}};
  parameters.fee = 10000000;
  parameters.messages = {{"to the first address", bob.getAddress(0)}, {"to the second", shop}};
  const size_t sent = alice.transfer(parameters);
  const std::vector<std::string> both = {"to the first address", "to the second"};
  CHECK(alice.getTransaction(sent).messages == both);
  CHECK(settle(world.dispatcher, [&] { return bob.getTransactionCount() == 1; }));
  std::vector<std::string> read = bob.getTransaction(0).messages;
  std::sort(read.begin(), read.end());
  CHECK(read == both);
  world.node.mine(newAccount().address, 2);
  CHECK(settle(world.dispatcher, [&] { return bob.getTransaction(0).blockHeight + 2 == world.node.height() && alice.getTransaction(sent).blockHeight + 2 == world.node.height(); }));

  // The one who has sent it cannot read it in the chain, so it must not be lost by looking through the chain again
  alice.rescan();
  CHECK(settle(world.dispatcher, [&] { return alice.getBlockCount() == world.node.height() && world.money(alice) > 0; }));
  const WalletTransactionWithTransfers kept = alice.getTransaction(alice.getTransaction(sent).hash);
  CHECK(kept.transaction.messages == both && kept.transaction.state == WalletTransactionState::SUCCEEDED);
  size_t strangers = 0;
  for (const WalletTransfer& transfer : kept.transfers) {
    strangers += transfer.address == bob.getAddress(0) || transfer.address == shop;
  }
  CHECK(strangers == 2);

  // Without a fee, for a time
  parameters.ttl = static_cast<uint64_t>(time(nullptr)) + 600;
  CHECK(check::throws([&] { alice.transfer(parameters); }));
  parameters.fee = 0;
  CHECK(settle(world.dispatcher, [&] { return alice.getActualBalance() > 20000000000; }));
  alice.transfer(parameters);
  CHECK(world.node.pool() == 1);
}

TEST("a wallet that only looks makes addresses and sees what comes to them") {
  World world("looking");
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  const AccountKeys funder = newAccount();
  WalletGreen owner(world.dispatcher, world.node.currency, world.proxy);
  WalletGreen shop(world.dispatcher, world.node.currency, world.proxy);
  make(owner, keys);
  shop.initializeWithViewKey(keys.viewSecretKey, "p");
  shop.createAddress_WG(keys.address.spendPublicKey);
  CHECK(shop.isViewOnly() && !owner.isViewOnly());
  const std::string address = shop.createNextAddress();
  CHECK(address == owner.createNextAddress() && address != owner.getAddress(0));
  const std::vector<Coin> coins = enrich(world.node, funder);
  CHECK(world.node.send(pay(funder, coins[0], world.address(address), 10000000)).m_added_to_pool);
  world.node.mine(funder.address, UNLOCK + 1);
  const uint64_t sum = coins[0].amount - 10000000;
  CHECK(settle(world.dispatcher, [&] { return shop.getActualBalance(address) == sum && owner.getActualBalance(address) == sum; }));

  TransactionParameters parameters;
  parameters.destinations = {{OLD_STRANGER, 1000000000}};
  parameters.changeDestination = owner.getAddress(0);
  parameters.fee = 10000000;
  CHECK(check::throws([&] { shop.transfer(parameters); }));
  owner.transfer(parameters);
  CHECK(world.node.pool() == 1);
}

TEST("the seed brings back all the addresses that were used") {
  World world("row");
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  const AccountKeys funder = newAccount();
  const std::vector<Coin> coins = enrich(world.node, funder);
  const auto numbered = [&](uint32_t number) { return AccountPublicAddress{addressPublicKey(keys.address.spendPublicKey, keys.viewSecretKey, number), keys.address.viewPublicKey}; };
  CHECK(world.node.send(pay(funder, coins[0], numbered(0), 10000000)).m_added_to_pool);
  CHECK(world.node.send(pay(funder, coins[1], numbered(5), 10000000)).m_added_to_pool);
  world.node.mine(funder.address, UNLOCK + 1);
  const uint64_t each = coins[0].amount - 10000000;

  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  make(wallet, keys);
  CHECK(settle(world.dispatcher, [&] { return world.money(wallet) == each && wallet.getBlockCount() == world.node.height(); }));
  wallet.restoreAddresses(30);
  CHECK(wallet.getAddressCount() == 30);
  CHECK(settle(world.dispatcher, [&] { return world.money(wallet) == 2 * each && wallet.getBlockCount() == world.node.height(); }));
  CHECK(wallet.dropUnusedAddresses(1) == 6 && wallet.getAddressCount() == 6);
  CHECK(wallet.getActualBalance(world.text(numbered(5))) == each && world.money(wallet) == 2 * each && wallet.getTransactionCount() == 2);
  CHECK(wallet.createNextAddress() == world.text(numbered(6)));

  // A deleted address does not give its number to another one
  wallet.deleteAddress(world.text(numbered(6)));
  CHECK(wallet.createNextAddress() == world.text(numbered(7)));

  // The money of all of them is spent together
  TransactionParameters parameters;
  parameters.destinations = {{OLD_STRANGER, each + each / 2}};
  parameters.changeDestination = wallet.getAddress(0);
  parameters.fee = 10000000;
  wallet.transfer(parameters);
  CHECK(world.node.pool() == 1);
}

// A script empties a wallet like this: it asks for the balance and sends all of it but the fee
TEST("a wallet can be emptied to the last crumb") {
  World world("crumbs");
  const AccountKeys funder = newAccount();
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  const Coin big = enrich(world.node, funder)[0];
  const std::vector<TransactionDestinationEntry> parts = {{5000000, keys.address}, {1234, keys.address}, {77, keys.address}, {9000, keys.address}, {10, keys.address}};
  CHECK(world.node.send(spend(funder, big, parts)).m_added_to_pool);
  world.node.mine(funder.address, UNLOCK + 1);
  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  make(wallet, keys);
  const uint64_t fee = world.node.currency.minimumFee();
  CHECK(settle(world.dispatcher, [&] { return wallet.getActualBalance() == 5010321; }));
  TransactionParameters all;
  all.destinations = {{OLD_STRANGER, wallet.getActualBalance() - fee}};
  all.changeDestination = wallet.getAddress(0);
  all.fee = fee;
  wallet.transfer(all);
  CHECK(world.node.pool() == 1 && world.money(wallet) == 0);
  wallet.shutdown();
}

TEST("a wallet saved at any moment knows all its payments") {
  World world("moment");
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  make(wallet, keys);
  world.node.mine(keys.address, 5);
  CHECK(settle(world.dispatcher, [&] { return wallet.getTransactionCount() == 5; }));
  world.node.mine(keys.address, 5);
  // The thread that reads the chain has seen them, the wallet has not been told
  std::this_thread::sleep_for(1s);
  const std::string file = save(wallet);
  CHECK(wallet.getTransactionCount() == 10);
  WalletGreen again(world.dispatcher, world.node.currency, world.proxy);
  open(again, file);
  CHECK(again.getTransactionCount() == 10 && world.money(again) == world.node.received(keys));

  // The same with an address that goes away at such a moment
  const std::string second = wallet.createNextAddress();
  world.node.mine(world.address(second), 3);
  std::this_thread::sleep_for(500ms);
  wallet.deleteAddress(second);
  CHECK(settle(world.dispatcher, [&] { return wallet.getBlockCount() == world.node.height(); }));
  CHECK(world.money(wallet) == world.node.received(keys));
}

// Does not answer about blocks at all until it is allowed to
class Silent : public InProcessNode {
public:
  using InProcessNode::InProcessNode;
  void queryBlocks(std::vector<Crypto::Hash>&& known, uint64_t timestamp, std::vector<BlockShortEntry>& blocks, uint32_t& start, const Callback& callback) override {
    const std::lock_guard lock(m_mutex);
    if (!m_isSilent) {
      InProcessNode::queryBlocks(std::move(known), timestamp, blocks, start, callback);
      return;
    }
    m_questions.push_back([this, known = std::move(known), timestamp, &blocks, &start, callback]() mutable {
      InProcessNode::queryBlocks(std::move(known), timestamp, blocks, start, callback);
    });
  }
  size_t waiting() {
    const std::lock_guard lock(m_mutex);
    return m_questions.size();
  }
  // The answers come when nobody waits for them any more
  void speak() {
    std::vector<std::function<void()>> questions;
    {
      const std::lock_guard lock(m_mutex);
      m_isSilent = false;
      questions.swap(m_questions);
    }
    for (const auto& question : questions) {
      question();
    }
  }

private:
  std::mutex m_mutex;
  bool m_isSilent = true;
  std::vector<std::function<void()>> m_questions;
};

// Windows gives five seconds to a program whose window has been closed
TEST("a wallet is saved at once even if the node is silent") {
  Node node("silent");
  Ready ready(node);
  Silent proxy(*node.node, ready);
  start(proxy);
  System::Dispatcher dispatcher;
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  node.mine(keys.address, 5);
  WalletGreen wallet(dispatcher, node.currency, proxy);
  make(wallet, keys);
  CHECK(wait([&] { return proxy.waiting() > 0; }));
  auto saved = std::async(std::launch::async, [&] {
    if (!wait([&] { return proxy.waiting() > 1; }, 3s)) {
      proxy.speak();
      return false;
    }
    return true;
  });
  const auto begin = std::chrono::steady_clock::now();
  save(wallet);
  CHECK(std::chrono::steady_clock::now() - begin < 2s);
  CHECK(saved.get());

  proxy.speak();
  CHECK(settle(dispatcher, [&] { return wallet.getBlockCount() == node.height(); }));
  CHECK(wallet.getTransactionCount() == 5);
  wallet.shutdown();
  proxy.shutdown();
}

// Whoever listens to the chain in the place of a wallet
class Listener : public IBlockchainConsumer {
public:
  void addObserver(IBlockchainConsumerObserver*) override {}
  void removeObserver(IBlockchainConsumerObserver*) override {}
  SynchronizationStart getSyncStart() override { return {0, 0}; }
  const std::unordered_set<Crypto::Hash>& getKnownPoolTxIds() const override { return m_nothing; }
  void onBlockchainDetach(uint32_t) override {}
  bool onNewBlocks(const CompleteBlock*, uint32_t, uint32_t) override { return true; }
  std::error_code onPoolUpdated(const std::vector<std::unique_ptr<ITransactionReader>>&, const std::vector<Crypto::Hash>&) override { return {}; }
  std::error_code addUnconfirmedTransaction(const ITransactionReader&) override { ++payments; return {}; }
  void removeUnconfirmedTransaction(const Crypto::Hash&) override {}

  int payments = 0;

private:
  std::unordered_set<Crypto::Hash> m_nothing;
};

// To save the wallet, the thread that reads the chain is stopped and started again. A payment made at that moment used to be refused
TEST("a payment made right after the wallet was saved is not refused") {
  World world("at-once");
  const AccountKeys owner = newAccount();
  const Transaction payment = pay(owner, enrich(world.node, owner)[0], owner.address, 10000000);
  const auto reader = createTransactionPrefix(payment);
  Listener listener;
  BlockchainSynchronizer synchronizer(world.proxy, world.node.currency.genesisBlockHash());
  synchronizer.addConsumer(&listener);
  constexpr int TIMES = 100;
  for (int i = 0; i < TIMES; ++i) {
    synchronizer.start();
    CHECK(!synchronizer.addUnconfirmedTransaction(*reader).get());
    synchronizer.stop();
  }
  CHECK(listener.payments == TIMES);
  CHECK(check::throws([&] { synchronizer.addUnconfirmedTransaction(*reader); }));
}

// Fails to answer once in the middle, as a node behind a bad connection does
class Flaky : public InProcessNode {
public:
  using InProcessNode::InProcessNode;
  void queryBlocks(std::vector<Crypto::Hash>&& known, uint64_t timestamp, std::vector<BlockShortEntry>& blocks, uint32_t& start, const Callback& callback) override {
    if (++m_questions == 2) {
      callback(std::make_error_code(std::errc::connection_reset));
      return;
    }
    InProcessNode::queryBlocks(std::move(known), timestamp, blocks, start, callback);
  }
  int questions() const { return m_questions; }

private:
  std::atomic<int> m_questions = 0;
};

TEST("a wallet goes on reading after a failure of the node and does not wait for a new block") {
  Node node("flaky");
  Ready ready(node);
  Flaky proxy(*node.node, ready);
  start(proxy);
  System::Dispatcher dispatcher;
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  node.mine(keys.address, 2000);
  WalletGreen wallet(dispatcher, node.currency, proxy);
  make(wallet, keys);
  CHECK(settle(dispatcher, [&] { return wallet.getBlockCount() == node.height(); }, 25s));
  CHECK(proxy.questions() > 2 && wallet.getTransactionCount() == 2000);
  wallet.shutdown();
  proxy.shutdown();
}

// A shop looks how far the wallet has read, takes the payments up to there and never looks at them again
TEST("a wallet does not count a block before it knows the payments in it") {
  World world("order");
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  world.node.mine(keys.address, 300);
  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  make(wallet, keys);
  const auto end = std::chrono::steady_clock::now() + 60s;
  size_t looks = 0;
  bool isRight = true;
  while (wallet.getBlockCount() != world.node.height() && std::chrono::steady_clock::now() < end) {
    // Between any two pieces of news
    world.dispatcher.yield();
    isRight &= wallet.getTransactionCount() + 1 >= wallet.getBlockCount();
    ++looks;
  }
  CHECK(isRight && wallet.getBlockCount() == world.node.height() && looks > 0);
  CHECK(world.money(wallet) == world.node.received(keys));
}

TEST("the time of a long history grows with its length and no faster") {
  World world("long");
  const AccountKeys keys = accountOf(generateKeyPair().secretKey);
  const auto look = [&] {
    const uint64_t money = world.node.received(keys);
    WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
    const auto begin = std::chrono::steady_clock::now();
    make(wallet, keys);
    CHECK(settle(world.dispatcher, [&] { return wallet.getBlockCount() == world.node.height() && world.money(wallet) == money; }, 60s));
    CHECK(wallet.getTransactionCount() + 1 == world.node.height());
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
  };
  world.node.mine(keys.address, 1000);
  look();
  const double small = look();
  world.node.mine(keys.address, 3000);
  const double big = look();
  std::cout << "      1000 payments " << small << " s, 4000 payments " << big << " s\n";
  // Four times as many: with a walk over all the coins at every payment it would be about sixteen times as long
  CHECK(big < small * 9 + 0.3);
}

TEST("an old file is put aside before it is written over") {
  World world("aside");
  const std::filesystem::path folder = std::filesystem::temp_directory_path() / "soldo-check-aside-files";
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  const auto read = [](const std::string& path) {
    std::string content;
    require(Common::loadFileToString(path, content), "the file is read");
    return content;
  };
  for (const char* const old : {FILE_OF_SLDW, FILE_OF_SLDP}) {
    const std::string path = (folder / (old == FILE_OF_SLDW ? "sldw.wallet" : "sldp.wallet")).string();
    require(Common::saveStringToFile(path, binary(old)), "the old file is written");
    OpenWallet wallet(world.dispatcher, world.node.currency, world.proxy);
    CHECK(check::throws([&] { wallet.open(path, "another"); }));
    CHECK(std::filesystem::file_size(path) == binary(old).size() && !std::filesystem::exists(path + ".before-787"));
    wallet.open(path, "old password");
    CHECK(wallet.keptCopy() == path + ".before-787");
    const size_t addresses = wallet->getAddressCount();
    const size_t transactions = wallet->getTransactionCount();
    wallet.close();
    CHECK(read(path + ".before-787") == binary(old) && read(path) != binary(old));

    OpenWallet again(world.dispatcher, world.node.currency, world.proxy);
    again.open(path, "old password");
    CHECK(!again.keptCopy() && again->loadedVersion() == 6 && again->getAddressCount() == addresses && again->getTransactionCount() == transactions);
    again.close();
  }
  std::filesystem::remove_all(folder);
}

TEST("the keys of the first wallets, from a file of their own, are read") {
  // As the programs of 2014-2016 wrote it: the account in the portable storage, under a key made of the password
  const std::string path = (std::filesystem::temp_directory_path() / "soldo-check-first.keys").string();
  const AccountKeys keys = accountOf(secret(SPEND));
  AccountBase account;
  account.setAccountKeys(keys);
  std::string plain = storeToBinaryKeyValue(account);
  Crypto::chacha_key key;
  Crypto::cn_context context;
  Crypto::generate_chacha8_key(context, "first password", key);
  auto iv = Crypto::rand<Crypto::chacha_iv>();
  std::string cipher(plain.size(), '\0');
  Crypto::chacha8(plain.data(), plain.size(), key, iv, cipher.data());
  std::stringstream content;
  Common::StdOutputStream stream(content);
  BinaryOutputStreamSerializer serializer(stream);
  serializer(iv, "iv");
  serializer(cipher, "account_data");
  require(Common::saveStringToFile(path, content.str()), "the file is written");

  const AccountKeys got = readKeysFile(path, "first password");
  CHECK(got.spendSecretKey == keys.spendSecretKey && got.viewSecretKey == keys.viewSecretKey);
  CHECK(check::throws([&] { readKeysFile(path, "another"); }));
  require(Common::saveStringToFile(path, content.str().substr(0, content.str().size() / 2)), "half of the file is written");
  CHECK(check::throws([&] { readKeysFile(path, "first password"); }));
  std::filesystem::remove(path);
}

TEST("a file with a hardware key opens with it and the password, and with nothing less") {
  World world("device");
  const AccountKeys keys = accountOf(secret(SPEND));
  Crypto::Hash answer{};
  answer.data[0] = 5;
  const auto opens = [&](const std::string& data, const std::string& password, const AskDevice& ask) {
    WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
    wallet.askDeviceBy(ask);
    try {
      open(wallet, data, password);
    } catch (const std::exception&) {
      return false;
    }
    const bool isRight = wallet.getAddressSpendKey(0).secretKey == keys.spendSecretKey;
    wallet.shutdown();
    return isRight;
  };
  std::string asked;
  const AskDevice right = [&](const std::string& record) { asked = record; return answer; };
  const AskDevice wrong = [&](const std::string&) { return Crypto::Hash{}; };
  const AskDevice absent = [&](const std::string&) -> Crypto::Hash { throw std::runtime_error("nobody has touched the key"); };

  WalletGreen wallet(world.dispatcher, world.node.currency, world.proxy);
  make(wallet, keys);
  const std::string before = save(wallet);
  wallet.setDevice("the record", answer);
  const std::string locked = save(wallet);
  CHECK(opens(locked, "p", right) && asked == "the record");
  CHECK(!opens(locked, "q", right));
  CHECK(!opens(locked, "p", wrong));
  CHECK(!opens(locked, "p", absent));
  CHECK(!opens(locked, "p", nullptr));
  CHECK(opens(before, "p", nullptr));

  // Neither the password nor the saving asks for the key again
  wallet.changePassword("p", "q");
  const std::string changed = save(wallet);
  CHECK(opens(changed, "q", right) && !opens(changed, "p", right) && !opens(changed, "q", wrong));
  wallet.setDevice({}, {});
  asked.clear();
  CHECK(opens(save(wallet), "q", right) && asked.empty());
  wallet.shutdown();
}

TEST("the answer of a hardware key is understood, whatever it is") {
  // The hash of the site, flags, counter, kind, length of the number, the number, the public key (here nothing), extensions
  const auto answer = [](char flags, const std::string& extensions) {
    return std::string(32, 'h') + flags + std::string(4, '\0') + std::string(16, 'k') + std::string("\0\3", 2) + "num" + extensions;
  };
  const std::string yes = "\xa1\x6bhmac-secret\xf5";
  CHECK(HardwareKey::hasSecret(answer('\xc5', yes)));
  CHECK(!HardwareKey::hasSecret(answer('\x45', yes)));
  CHECK(!HardwareKey::hasSecret(answer('\xc5', "\xa1\x6bhmac-secret\xf4")));
  const std::string good = answer('\xc5', yes);
  for (size_t length = 0; length < good.size(); ++length) {
    CHECK(!HardwareKey::hasSecret(good.substr(0, length)));
  }
  for (const char* const record : {"", "\1", "\2 a record of a program that is not written yet, long enough"}) {
    CHECK(check::throws([&] { HardwareKey::secretOf(record); }));
  }
  std::cout << "    hardware keys are " << (HardwareKey::isPossible() ? "possible" : "impossible") << " here\n";
}

int main() { return check::run(); }
