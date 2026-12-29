// The stack of a task in the systems where we have to give it ourselves. The page below it belongs to nobody: an overflow stops
// the program at once instead of quietly spoiling what lies next in memory.
#pragma once

#include <cstddef>
#include <new>

#include <sys/mman.h>
#include <unistd.h>

namespace System {

class ContextStack {
public:
  // Only the touched part takes real memory
  static constexpr size_t SIZE = 1024 * 1024;

  // Returns the beginning of the usable part
  static void* allocate() {
    void* const whole = mmap(nullptr, SIZE + page(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (whole == MAP_FAILED) {
      throw std::bad_alloc();
    }
    mprotect(whole, page(), PROT_NONE);
    return static_cast<char*>(whole) + page();
  }

  static void release(void* stack) {
    if (stack != nullptr) {
      munmap(static_cast<char*>(stack) - page(), SIZE + page());
    }
  }

private:
  static size_t page() {
    static const size_t size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    return size;
  }
};

}
