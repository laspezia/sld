#include "ProofChecker.h"

#include <algorithm>
#include <atomic>
#include <thread>

#include "CryptoNoteFormatUtils.h"
#include "CryptoNoteTools.h"

namespace CryptoNote {

void ProofChecker::setThreads(unsigned count) {
  m_threads = count != 0 ? count : std::max(1u, std::thread::hardware_concurrency() / 2);
}

Crypto::cn_context& ProofChecker::context(size_t number) {
  // Each takes a couple of megabytes
  while (m_contexts.size() <= number) {
    m_contexts.push_back(std::make_unique<Crypto::cn_context>());
  }
  return *m_contexts[number];
}

void ProofChecker::prepare(const std::vector<Block>& blocks) {
  m_ready.clear();
  const size_t threads = std::min<size_t>(m_threads, blocks.size());
  if (threads < 2) {
    return;
  }

  struct Item {
    BinaryArray blob;
    Crypto::Hash proof;
  };
  std::vector<Item> items;
  for (const Block& block : blocks) {
    Item item;
    if (getProofOfWorkBlob(block, item.blob)) {
      items.push_back(std::move(item));
    }
  }

  std::atomic<size_t> next = 0;
  const auto work = [&](Crypto::cn_context& own) {
    for (size_t i = next++; i < items.size(); i = next++) {
      computeProofOfWork(own, items[i].blob, items[i].proof);
    }
  };

  context(threads - 1);
  {
    std::vector<std::jthread> helpers;
    for (size_t i = 1; i < threads; ++i) {
      helpers.emplace_back([&, i] { work(*m_contexts[i]); });
    }
    work(*m_contexts[0]);
  }

  for (const Item& item : items) {
    m_ready.emplace(getBinaryArrayHash(item.blob), item.proof);
  }
}

bool ProofChecker::proof(const Block& block, Crypto::Hash& result) {
  BinaryArray blob;
  if (!getProofOfWorkBlob(block, blob)) {
    return false;
  }

  const auto found = m_ready.find(getBinaryArrayHash(blob));
  if (found != m_ready.end()) {
    result = found->second;
  } else {
    computeProofOfWork(context(0), blob, result);
  }
  return true;
}

}
