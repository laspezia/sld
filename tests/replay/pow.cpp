#include "Common/StringTools.h"
#include "passes.h"

using namespace CryptoNote;

namespace replay {

// The difficulty is taken from the file: the "rules" pass proves that it is the right one.
void checkProofOfWork(ChainFile& chain, const Currency& currency, const Options& options, Report& report) {
  constexpr uint32_t BATCH = 1024;
  const uint32_t end = std::min(options.to, chain.size());
  const uint32_t begin = std::max(options.from, 1u);

  std::vector<std::unique_ptr<Crypto::cn_context>> contexts;
  for (unsigned i = 0; i < options.threads; ++i) {
    contexts.push_back(std::make_unique<Crypto::cn_context>());
  }

  Progress progress("proof of work, from " + std::to_string(begin) + " with step " + std::to_string(options.step) + ':',
    end > begin ? (uint64_t(end) - begin + options.step - 1) / options.step : 0);
  uint64_t done = 0;
  std::vector<std::string> failures(BATCH);
  for (uint64_t first = begin; first < end; first += BATCH) {
    const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(BATCH, end - first));
    const uint32_t base = static_cast<uint32_t>(first);
    const uint32_t skip = (options.step - (base - begin) % options.step) % options.step;
    if (skip >= count) {
      continue;
    }

    chain.read(base - 1, count + 1);
    const uint32_t items = (count - skip + options.step - 1) / options.step;
    forEach(items, options.threads, [&](size_t i, unsigned worker) {
      const uint32_t height = base + skip + static_cast<uint32_t>(i) * options.step;
      try {
        const StoredBlock stored = parseBlock(chain.raw(height));
        const difficulty_type difficulty = stored.cumulativeDifficulty - parseBlock(chain.raw(height - 1)).cumulativeDifficulty;
        Crypto::Hash work;
        failures[i] = currency.checkProofOfWork(*contexts[worker], stored.block, difficulty, work)
          ? std::string() : Common::podToHex(work) + " difficulty " + std::to_string(difficulty);
      } catch (const std::exception& e) {
        failures[i] = e.what();
      }
    });
    for (uint32_t i = 0; i < items; ++i) {
      if (!failures[i].empty()) {
        report.add(base + skip + i * options.step, {"wrong proof of work", failures[i]});
      }
    }
    done += items;
    progress.at(done);
  }
  std::cout << "proofs checked " << done << '\n';
}

}  // namespace replay
