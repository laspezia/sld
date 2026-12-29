#pragma once

#include <cstdint>
#include <filesystem>

#include "CryptoNoteCore/Currency.h"
#include "Logging/ILogger.h"
#include "chain_file.h"
#include "report.h"

namespace replay {

struct Options {
  uint32_t from = 0;
  uint32_t to = UINT32_MAX;
  uint32_t step = 1;
  uint32_t cut = 0;
  unsigned threads = 1;
  bool checkpoints = true;
};

uint32_t lastCheckpoint();

// Every rule except proof of work, block by block, then every ring signature.
void checkRules(ChainFile& chain, const CryptoNote::Currency& currency, const Options& options, Report& report);

void checkProofOfWork(ChainFile& chain, const CryptoNote::Currency& currency, const Options& options, Report& report);

// Gives the blocks to a real core in the other folder, the way the network does.
void feedCore(const std::filesystem::path& source, const std::filesystem::path& target, const CryptoNote::Currency& currency,
  const Options& options, Report& report);

}  // namespace replay
