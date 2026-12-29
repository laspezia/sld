// Runs a real chain through the present code. It needs the chain files, so it is not a part of ctest.
//
//   replay rules <folder> [--from H] [--to H] [--threads N]
//   replay pow   <folder> [--from H] [--to H] [--step N] [--threads N]
//   replay feed  <folder> <other folder> [--cut N] [--to H] [--no-checkpoints]
//
// The rules always start from the first block; --from only skips the slow ring signatures below H.
// "rules" and "pow" only read. "feed" writes into the other folder: either an empty one, then the chain grows from the
// first block, or a copy of the chain, then --cut takes the last N blocks off the copy and the core gets them again.
#include <charconv>
#include <cstring>
#include <string_view>

#include "Logging/LoggerGroup.h"
#include "passes.h"

using namespace replay;

namespace {

uint32_t number(std::string_view text) {
  uint32_t value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc() || end != text.data() + text.size()) {
    throw std::invalid_argument("not a number: " + std::string(text));
  }
  return value;
}

int run(const std::vector<std::string_view>& arguments) {
  std::vector<std::string_view> names;
  Options options;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string_view argument = arguments[i];
    const auto value = [&] {
      if (++i == arguments.size()) {
        throw std::invalid_argument("no value after " + std::string(argument));
      }
      return number(arguments[i]);
    };

    if (argument == "--from") options.from = value();
    else if (argument == "--to") options.to = value();
    else if (argument == "--step") options.step = std::max(1u, value());
    else if (argument == "--cut") options.cut = value();
    else if (argument == "--threads") options.threads = std::max(1u, value());
    else if (argument == "--no-checkpoints") options.checkpoints = false;
    else if (argument.starts_with("--")) throw std::invalid_argument("unknown option " + std::string(argument));
    else names.push_back(argument);
  }

  const bool feed = !names.empty() && names[0] == "feed";
  if (names.size() != (feed ? 3u : 2u)) {
    throw std::invalid_argument("usage: replay rules|pow <folder> | replay feed <folder> <other folder>");
  }

  Logging::LoggerGroup silent;
  const CryptoNote::Currency currency = CryptoNote::CurrencyBuilder(silent).currency();
  Report report(lastCheckpoint());

  if (feed) {
    feedCore(names[1], names[2], currency, options, report);
  } else {
    ChainFile chain{std::filesystem::path(names[1])};
    std::cout << "blocks " << chain.size() << ", bytes " << chain.bytes() << std::endl;
    if (names[0] == "rules") {
      checkRules(chain, currency, options, report);
    } else if (names[0] == "pow") {
      checkProofOfWork(chain, currency, options, report);
    } else {
      throw std::invalid_argument("unknown pass " + std::string(names[0]));
    }
  }

  report.print();
  return report.clean() ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run({argv + 1, argv + argc});
  } catch (const std::exception& e) {
    std::cerr << "replay: " << e.what() << '\n';
    return 2;
  }
}
