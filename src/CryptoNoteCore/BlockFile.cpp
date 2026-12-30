#include "BlockFile.h"

#include <algorithm>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace CryptoNote {

namespace {

constexpr size_t MAX_PIECE = 64 * 1024 * 1024;

[[noreturn]] void fail(const char* what) {
#ifdef _WIN32
  const int error = static_cast<int>(::GetLastError());
#else
  const int error = errno;
#endif
  throw std::system_error(error, std::system_category(), std::string("The file with blocks: ") + what);
}

#ifdef _WIN32
// An ordinary file in Windows lets readers in one at a time, however many threads there are. This way each waits only for its own piece.
class Operation {
public:
  Operation() : m_done(::CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    if (m_done == nullptr) {
      fail("cannot create an event");
    }
  }
  ~Operation() { ::CloseHandle(m_done); }
  Operation(const Operation&) = delete;
  Operation& operator=(const Operation&) = delete;

  // How many bytes have been read or written, 0 if it has failed
  template <typename Start>
  DWORD run(void* file, uint64_t offset, Start start) {
    OVERLAPPED place{};
    place.Offset = static_cast<DWORD>(offset);
    place.OffsetHigh = static_cast<DWORD>(offset >> 32);
    place.hEvent = m_done;
    DWORD count = 0;
    if (!start(&place) && ::GetLastError() != ERROR_IO_PENDING) {
      return 0;
    }
    return ::GetOverlappedResult(file, &place, &count, TRUE) ? count : 0;
  }

private:
  void* m_done;
};

Operation& operation() {
  thread_local Operation own;
  return own;
}
#endif

}

#ifdef _WIN32

BlockFile::BlockFile(const std::filesystem::path& path) :
  m_file(::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr)) {
  if (m_file == INVALID_HANDLE_VALUE) {
    if (::GetLastError() == ERROR_SHARING_VIOLATION) {
      throw std::runtime_error("another daemon already works with this chain. Stop it, or give this one a chain of its own: data-dir");
    }
    fail("cannot open");
  }
}

BlockFile::~BlockFile() { ::CloseHandle(m_file); }

uint64_t BlockFile::size() const {
  LARGE_INTEGER size;
  if (!::GetFileSizeEx(m_file, &size)) {
    fail("cannot get the size");
  }
  return static_cast<uint64_t>(size.QuadPart);
}

std::string BlockFile::read(uint64_t offset, size_t bytes) const {
  std::string data(bytes, '\0');
  for (size_t done = 0; done < bytes;) {
    const DWORD count = operation().run(m_file, offset + done, [&](OVERLAPPED* place) {
      return ::ReadFile(m_file, data.data() + done, static_cast<DWORD>(std::min(MAX_PIECE, bytes - done)), nullptr, place);
    });
    if (count == 0) {
      fail("cannot read");
    }
    done += count;
  }
  return data;
}

void BlockFile::write(uint64_t offset, std::string_view data) {
  while (!data.empty()) {
    const DWORD count = operation().run(m_file, offset, [&](OVERLAPPED* place) {
      return ::WriteFile(m_file, data.data(), static_cast<DWORD>(std::min(MAX_PIECE, data.size())), nullptr, place);
    });
    if (count == 0) {
      fail("cannot write");
    }
    offset += count;
    data.remove_prefix(count);
  }
}

void BlockFile::flush() {
  if (!::FlushFileBuffers(m_file)) {
    fail("cannot flush");
  }
}

#else

BlockFile::BlockFile(const std::filesystem::path& path) : m_file(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644)) {
  if (m_file < 0) {
    fail("cannot open");
  }
}

BlockFile::~BlockFile() { ::close(m_file); }

uint64_t BlockFile::size() const {
  struct stat info;
  if (::fstat(m_file, &info) != 0) {
    fail("cannot get the size");
  }
  return static_cast<uint64_t>(info.st_size);
}

std::string BlockFile::read(uint64_t offset, size_t bytes) const {
  std::string data(bytes, '\0');
  for (size_t done = 0; done < bytes;) {
    const ssize_t count = ::pread(m_file, data.data() + done, std::min(MAX_PIECE, bytes - done), static_cast<off_t>(offset + done));
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      fail("cannot read");
    }
    done += static_cast<size_t>(count);
  }
  return data;
}

void BlockFile::write(uint64_t offset, std::string_view data) {
  while (!data.empty()) {
    const ssize_t count = ::pwrite(m_file, data.data(), std::min(MAX_PIECE, data.size()), static_cast<off_t>(offset));
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      fail("cannot write");
    }
    offset += static_cast<uint64_t>(count);
    data.remove_prefix(static_cast<size_t>(count));
  }
}

void BlockFile::flush() {
#ifdef __APPLE__
  const int result = ::fsync(m_file);
#else
  const int result = ::fdatasync(m_file);
#endif
  if (result != 0) {
    fail("cannot flush");
  }
}

#endif

}
