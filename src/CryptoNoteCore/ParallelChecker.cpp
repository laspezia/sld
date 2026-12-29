#include "ParallelChecker.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>

#include "CryptoNoteFormatUtils.h"
#include "CryptoNoteTools.h"

namespace CryptoNote {

namespace {

// The order of the main subgroup of the curve: multiplied by it, a proper point becomes the neutral one.
const Crypto::KeyImage GROUP_ORDER = {{
  0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10}};
const Crypto::KeyImage NEUTRAL = {{1}};

// The outputs of a ring lie all over the chain, and reading them is mostly waiting for the disk. The more is asked at once, the
// sooner everything comes.
constexpr size_t READERS = 16;
// Of the signatures checked in the pool. A result is a couple of hundred bytes.
constexpr size_t KEPT_RINGS = 50000;

// Runs work(item, thread) for all the items below the count
template <typename Work>
void share(size_t count, size_t threads, const Work& work) {
  threads = std::min(threads, count);
  std::atomic<size_t> next = 0;
  const auto run = [&](size_t thread) {
    for (size_t i = next++; i < count; i = next++) {
      work(i, thread);
    }
  };
  std::vector<std::jthread> helpers;
  for (size_t i = 1; i < threads; ++i) {
    helpers.emplace_back(run, i);
  }
  run(0);
}

}

void ParallelChecker::setThreads(unsigned count) {
  m_threads = count != 0 ? count : std::max(1u, std::thread::hardware_concurrency() / 2);
}

Crypto::cn_context& ParallelChecker::context(size_t number) {
  // Each takes a couple of megabytes
  while (m_contexts.size() <= number) {
    m_contexts.push_back(std::make_unique<Crypto::cn_context>());
  }
  return *m_contexts[number];
}

void ParallelChecker::forget() {
  m_proofs.clear();
  m_rings.clear();
}

void ParallelChecker::prepare(const std::vector<Work>& blocks, const RingReader& reader) {
  std::vector<Proof> proofs;
  std::vector<Input> inputs;
  for (const Work& work : blocks) {
    Proof proof{work.block.majorVersion, {}, {}};
    if (getProofOfWorkBlob(work.block, proof.blob)) {
      proofs.push_back(std::move(proof));
    }
    for (const Transaction& tx : work.transactions) {
      addInputs(tx, 0, tx.inputs.size(), inputs);
    }
  }
  compute(std::move(proofs), std::move(inputs), reader);
}

void ParallelChecker::prepare(const Transaction& transaction, size_t first, size_t count, const RingReader& reader) {
  std::vector<Input> inputs;
  addInputs(transaction, first, count, inputs);
  if (inputs.size() > 1) {
    compute({}, std::move(inputs), reader);
  }
}

void ParallelChecker::addInputs(const Transaction& transaction, size_t first, size_t count, std::vector<Input>& inputs) const {
  const Crypto::Hash prefixHash = getObjectHash(static_cast<const TransactionPrefix&>(transaction));
  const size_t end = std::min({first + count, transaction.inputs.size(), transaction.signatures.size()});
  for (size_t i = first; i < end; ++i) {
    if (std::holds_alternative<KeyInput>(transaction.inputs[i].base())) {
      const Crypto::Hash id = ringId(transaction, prefixHash, i);
      if (m_rings.count(id) == 0) {
        inputs.push_back({&transaction, prefixHash, i, id, {}, {}});
      }
    }
  }
}

void ParallelChecker::compute(std::vector<Proof> proofs, std::vector<Input> inputs, const RingReader& reader) {
  if (m_threads < 2) {
    return;
  }

  share(inputs.size(), READERS, [&](size_t i, size_t) {
    try {
      inputs[i].ring = reader(std::get<KeyInput>(inputs[i].transaction->inputs[inputs[i].number]));
    } catch (const std::exception&) {
      // It will come up again in its turn, where there is somebody to catch it
    }
  });
  // Some of the outputs may be in these very blocks, then they are not in the chain yet
  std::erase_if(inputs, [](const Input& input) { return !input.ring; });

  const size_t count = proofs.size() + inputs.size();
  const size_t threads = std::min<size_t>(m_threads, count);
  if (threads != 0) {
    context(threads - 1);
  }
  share(count, threads, [&](size_t i, size_t thread) {
    if (i < proofs.size()) {
      computeProofOfWork(*m_contexts[thread], proofs[i].majorVersion, proofs[i].blob, proofs[i].result);
    } else {
      Input& input = inputs[i - proofs.size()];
      input.result = check(*input.transaction, input.prefixHash, input.number, std::move(*input.ring));
    }
  });

  if (!proofs.empty()) {
    m_proofs.clear();
  }
  for (const Proof& proof : proofs) {
    m_proofs.emplace(proofId(proof.majorVersion, proof.blob), proof.result);
  }
  for (Input& input : inputs) {
    remember(input.id, std::move(input.result));
  }
}

bool ParallelChecker::proof(const Block& block, Crypto::Hash& result) {
  BinaryArray blob;
  if (!getProofOfWorkBlob(block, blob)) {
    return false;
  }

  const auto found = m_proofs.find(proofId(block.majorVersion, blob));
  if (found != m_proofs.end()) {
    result = found->second;
  } else {
    computeProofOfWork(context(0), block.majorVersion, blob, result);
  }
  return true;
}

std::optional<RingCheck> ParallelChecker::ring(const Transaction& transaction, const Crypto::Hash& prefixHash, size_t input, const RingReader& reader) {
  const Crypto::Hash id = ringId(transaction, prefixHash, input);
  const auto found = m_rings.find(id);
  if (found != m_rings.end()) {
    return found->second;
  }

  std::optional<Ring> outputs = reader(std::get<KeyInput>(transaction.inputs[input]));
  if (!outputs) {
    return std::nullopt;
  }
  const RingCheck result = check(transaction, prefixHash, input, std::move(*outputs));
  remember(id, result);
  return result;
}

void ParallelChecker::remember(const Crypto::Hash& id, RingCheck result) {
  if (m_rings.size() >= KEPT_RINGS) {
    m_rings.clear();
  }
  m_rings.emplace(id, std::move(result));
}

// The hash of the prefix covers the inputs, but not the signatures.
// The work is done for the outer block, and the same outer block may be put around blocks of different versions
Crypto::Hash ParallelChecker::proofId(uint8_t majorVersion, BinaryArray blob) {
  blob.push_back(majorVersion);
  return getBinaryArrayHash(blob);
}

Crypto::Hash ParallelChecker::ringId(const Transaction& transaction, const Crypto::Hash& prefixHash, size_t input) {
  const std::vector<Crypto::Signature>& signatures = transaction.signatures[input];
  BinaryArray data(sizeof prefixHash + sizeof input + signatures.size() * sizeof(Crypto::Signature));
  std::memcpy(data.data(), &prefixHash, sizeof prefixHash);
  std::memcpy(data.data() + sizeof prefixHash, &input, sizeof input);
  if (!signatures.empty()) {
    std::memcpy(data.data() + sizeof prefixHash + sizeof input, signatures.data(), signatures.size() * sizeof(Crypto::Signature));
  }
  return getBinaryArrayHash(data);
}

RingCheck ParallelChecker::check(const Transaction& transaction, const Crypto::Hash& prefixHash, size_t number, Ring ring) {
  const KeyInput& input = std::get<KeyInput>(transaction.inputs[number]);
  RingCheck result;
  const std::vector<Crypto::Signature>& signatures = transaction.signatures[number];
  if (signatures.size() == ring.keys.size()) {
    std::vector<const Crypto::PublicKey*> keys;
    keys.reserve(ring.keys.size());
    for (const Crypto::PublicKey& key : ring.keys) {
      keys.push_back(&key);
    }
    result.isSignatureRight = Crypto::check_ring_signature(prefixHash, input.keyImage, keys, signatures.data());
  }
  // An image that is not a point at all has no right signature
  result.isImageProper = result.isSignatureRight && Crypto::scalarmultKey(input.keyImage, GROUP_ORDER) == NEUTRAL;
  result.unlockTimes = std::move(ring.unlockTimes);
  result.lastHeight = ring.lastHeight;
  return result;
}

}
