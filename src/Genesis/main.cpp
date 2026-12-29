// sldg - makes the first block of a new coin: a line for CryptoNoteConfig.h, the daemon is built with it after that.
#include <charconv>
#include <iostream>
#include <string>
#include <string_view>

#include "Common/ProgramOptions.h"
#include "Common/StringTools.h"
#include "CryptoNoteCore/CryptoNoteBasicImpl.h"
#include "Genesis/GenesisTransaction.h"

namespace po = Common::ProgramOptions;
using namespace CryptoNote;

namespace {

constexpr size_t DECIMALS = parameters::CRYPTONOTE_DISPLAY_DECIMAL_POINT;

// "50000" or "0.5" coins
uint64_t parseCoins(std::string_view text) {
  const size_t dot = text.find('.');
  std::string digits(text.substr(0, dot));
  std::string fraction(dot == std::string_view::npos ? std::string_view() : text.substr(dot + 1));
  if (fraction.size() > DECIMALS || (dot != std::string_view::npos && fraction.empty())) {
    throw std::runtime_error("a coin has " + std::to_string(DECIMALS) + " digits after the point");
  }
  digits += fraction + std::string(DECIMALS - fraction.size(), '0');
  uint64_t amount = 0;
  const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), amount);
  if (error != std::errc() || end != digits.data() + digits.size() || amount == 0) {
    throw std::runtime_error("wrong number of coins: " + std::string(text));
  }
  return amount;
}

std::optional<Premine> readPremine(const po::variables_map& options) {
  if (options.count("address") != options.count("premine")) {
    throw std::runtime_error("--address and --premine go together");
  }
  if (options.count("address") == 0) {
    return std::nullopt;
  }
  Premine premine;
  uint64_t prefix = 0;
  if (!parseAccountAddressString(prefix, premine.address, options["address"].as<std::string>()) ||
      prefix != parameters::CRYPTONOTE_PUBLIC_ADDRESS_BASE58_PREFIX) {
    throw std::runtime_error("this is not an address of " + std::string(CRYPTONOTE_NAME));
  }
  premine.amount = parseCoins(options["premine"].as<std::string>());
  return premine;
}

}

int main(int argc, char* argv[]) {
  po::options_description description("Options");
  description.add_options()
    ("help,h", "show this help")
    ("address", po::value<std::string>(), "who gets the coins of the first block")
    ("premine", po::value<std::string>(), "how many coins he gets");
  try {
    po::variables_map options;
    po::store(po::parse_command_line(argc, argv, description), options);
    po::notify(options);
    if (options.count("help") != 0) {
      std::cout << "Makes the first block of a new coin. Without options it is empty.\n\n" << description << std::endl;
      return 0;
    }
    const Transaction tx = makeGenesisTransaction(readPremine(options));
    std::cout << "Put this line into src/CryptoNoteConfig.h in the place of the old one and build everything again.\n"
      << "The chain begins anew with it, so an existing coin must never change it.\n\n"
      << "const char GENESIS_COINBASE_TX_HEX[] = \"" << Common::toHex(toBinaryArray(tx)) << "\";" << std::endl;
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
  }
}
