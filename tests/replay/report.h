// What a pass has found: a counter per kind of problem and the first few examples of each.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace replay {

struct Finding {
  std::string kind;
  std::string detail;
  bool broken = true;  // false: allowed by the present rules, but worth knowing
};

class Report {
public:
  // Below the last checkpoint the daemon trusts the hash alone, so what is wrong there is counted apart.
  explicit Report(uint32_t lastCheckpoint) : m_lastCheckpoint(lastCheckpoint) {}

  void add(uint32_t height, const Finding& finding) {
    Kind& kind = m_kinds[finding.kind];
    kind.broken = finding.broken;
    if (kind.count++ < SHOWN) {
      std::cout << (finding.broken ? "  ! " : "  - ") << height << "  " << finding.kind << (finding.detail.empty() ? "" : ": ") << finding.detail << std::endl;
    }
    kind.afterCheckpoint += height > m_lastCheckpoint;
    kind.first = std::min(kind.first, height);
    kind.last = std::max(kind.last, height);
  }

  void print() const {
    if (m_kinds.empty()) {
      std::cout << "findings: none\n";
    }
    for (const auto& [name, kind] : m_kinds) {
      std::cout << (kind.broken ? "BROKEN: " : "noted: ") << name << "  count " << kind.count << ", after the last checkpoint " << kind.afterCheckpoint
                << ", blocks " << kind.first << " .. " << kind.last << '\n';
    }
  }

  bool clean() const {
    return std::none_of(m_kinds.begin(), m_kinds.end(), [](const auto& entry) { return entry.second.broken; });
  }

private:
  static constexpr uint64_t SHOWN = 10;

  struct Kind {
    uint64_t count = 0;
    uint64_t afterCheckpoint = 0;
    uint32_t first = UINT32_MAX;
    uint32_t last = 0;
    bool broken = true;
  };

  uint32_t m_lastCheckpoint;
  std::map<std::string, Kind> m_kinds;
};

class Progress {
public:
  Progress(std::string name, uint64_t total) : m_name(std::move(name)), m_total(total) {}

  void at(uint64_t done) {
    const auto now = std::chrono::steady_clock::now();
    if (now - m_shown < std::chrono::seconds(30) && done != m_total) {
      return;
    }
    m_shown = now;
    const double seconds = std::chrono::duration<double>(now - m_start).count();
    std::cout << m_name << ' ' << done << " of " << m_total << ", " << static_cast<uint64_t>(seconds) << " s, "
              << static_cast<uint64_t>(seconds > 0 ? done / seconds : 0) << " per second" << std::endl;
  }

private:
  std::string m_name;
  uint64_t m_total;
  std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point m_shown = m_start;
};

// Calls body(item, worker) for every item. One thread means the calling one: no threads are started at all.
inline void forEach(size_t count, unsigned threads, const std::function<void(size_t, unsigned)>& body) {
  std::atomic<size_t> next = 0;
  const auto work = [&](unsigned worker) {
    for (size_t i = next++; i < count; i = next++) {
      body(i, worker);
    }
  };

  std::vector<std::jthread> pool;
  for (unsigned worker = 1; worker < threads; ++worker) {
    pool.emplace_back(work, worker);
  }
  work(0);
}

}  // namespace replay
