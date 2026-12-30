#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace Common {

class TakenByAnother : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// Two programs that save one and the same file would each wipe out what the other has written. So whoever opens it first holds a small file next
// to it, until the end or until the program falls.
class OnlyOne {
public:
  OnlyOne() = default;
  // Throws TakenByAnother if somebody holds it already, something else if nothing can be written there
  explicit OnlyOne(const std::string& path);
  OnlyOne(OnlyOne&& other) noexcept;
  OnlyOne& operator=(OnlyOne&& other) noexcept;
  ~OnlyOne() { release(); }

  void release() noexcept;

private:
  std::string m_path;
  intptr_t m_handle = -1;
};

}
