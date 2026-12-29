#include <algorithm>
#include <memory>

#include "Common/StringTools.h"
#include "CryptoNoteCore/ChainStore.h"
#include "CryptoNoteCore/Checkpoints.h"
#include "CryptoNoteCore/Core.h"
#include "CryptoNoteCore/CoreConfig.h"
#include "CryptoNoteCore/MinerConfig.h"
#include "CryptoNoteProtocol/CryptoNoteProtocolDefinitions.h"
#include "passes.h"

using namespace CryptoNote;

namespace replay {

namespace {

// Shows warnings and errors of the core, keeps its progress lines too, and counts what must not appear.
class CoreLog : public Logging::ILogger {
public:
  explicit CoreLog(Report& report) : m_report(report) {}

  void operator()(const std::string& category, Logging::Level level, Logging::LogTime, const std::string& body) override {
    std::string text;
    bool color = false;
    for (const char c : body) {
      if (c == COLOR_DELIMETER) {
        color = !color;
      } else if (!color && c != '\n' && c != '\r') {
        text += c;
      }
    }

    if (level <= Logging::WARNING) {
      const bool reward = text.find("INEXACT REWARD") != std::string::npos;
      const bool rebuild = text.find("rebuilding") != std::string::npos;
      m_report.add(height, {reward ? "the reward is not exact" : rebuild ? "the cache is rebuilt" : "the core complains",
        category + ": " + text, !reward && !rebuild});
    } else if (level == Logging::INFO && height == 0) {
      std::cout << "  " << category << ": " << text << std::endl;
    }
  }

  uint32_t height = 0;

private:
  Report& m_report;
};

// The core writes the same bytes the network's daemon has written.
bool sameBlocks(const std::filesystem::path& a, const std::filesystem::path& b, uint32_t from, uint32_t to) {
  ChainFile first(a);
  const ChainStore second(b, "chain.data");
  for (uint32_t at = from; at < to; at += 4096) {
    const uint32_t count = std::min(4096u, to - at);
    first.read(at, count);
    for (uint32_t i = at; i < at + count; ++i) {
      if (!std::ranges::equal(first.raw(i), second.blockData(i))) {
        std::cout << "block " << i << " is stored differently\n";
        return false;
      }
    }
  }
  return true;
}

}  // namespace

void feedCore(const std::filesystem::path& source, const std::filesystem::path& target, const Currency& currency,
    const Options& options, Report& report) {
  if (!std::filesystem::is_directory(target) || std::filesystem::equivalent(source, target)) {
    throw std::runtime_error("the core needs a folder of its own: it writes there");
  }

  ChainFile chain(source);
  const uint32_t end = std::min(options.to, chain.size());
  CoreLog log(report);
  auto owner = std::make_unique<core>(currency, nullptr, log);
  core& node = *owner;
  if (options.checkpoints) {
    Checkpoints checkpoints(log);
    for (const auto& point : CHECKPOINTS) {
      checkpoints.add_checkpoint(point.height, point.blockId);
    }
    node.set_checkpoints(std::move(checkpoints));
  }

  CoreConfig coreConfig;
  coreConfig.configFolder = target.string();
  coreConfig.checkThreads = options.threads;
  MinerConfig minerConfig;
  minerConfig.miningThreads = 0;
  if (!node.init(coreConfig, minerConfig, true)) {
    throw std::runtime_error("the core did not start");
  }

  if (options.cut != 0) {
    std::cout << "taking off " << options.cut << " blocks" << std::endl;
    node.rollback(options.cut);
  }

  const uint32_t begin = node.get_current_blockchain_height();
  std::cout << "the core has " << begin << " blocks, feeding up to " << end << std::endl;
  Progress progress("fed", end > begin ? end - begin : 0);
  constexpr uint32_t BATCH = 256;
  bool refused = false;
  for (uint32_t first = begin; first < end && !refused; first += BATCH) {
    const uint32_t count = std::min(BATCH, end - first);
    chain.read(first, count);
    std::vector<block_complete_entry> entries(count);
    for (uint32_t i = 0; i < count; ++i) {
      const StoredBlock stored = parseBlock(chain.raw(first + i));
      block_complete_entry& entry = entries[i];
      entry.block = Common::asString(toBinaryArray(stored.block));
      for (size_t i = 1; i < stored.transactions.size(); ++i) {
        entry.txs.push_back(Common::asString(toBinaryArray(stored.transactions[i].tx)));
      }
    }
    node.prepareBlocks(entries);

    for (uint32_t height = first; height < first + count && !refused; ++height) {
      log.height = height;
      const block_complete_entry& entry = entries[height - first];
      block_verification_context result{};
      node.handleBlockWithTransactions(entry, result, false);
      if (!result.m_added_to_main_chain) {
        report.add(height, {"the core refused a block", Common::podToHex(get_block_hash(parseBlock(chain.raw(height)).block))});
        refused = true;
      }
    }
    progress.at(first + count - begin);
  }

  const uint32_t height = node.get_current_blockchain_height();
  std::cout << "the core has " << height << " blocks, coins " << currency.formatAmount(node.getTotalGeneratedAmount())
            << ", transactions left in the pool " << node.get_pool_transactions_count() << std::endl;
  node.deinit();
  owner.reset();  // the last blocks reach the disk only when the files are closed

  if (height > begin && !sameBlocks(source, target, begin, height)) {
    report.add(height, {"the core stores blocks differently", ""});
  }
}

}  // namespace replay
