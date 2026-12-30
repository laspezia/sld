#include "OnlyOne.h"

#include <stdexcept>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Common {

OnlyOne::OnlyOne(const std::string& path) : m_path(path + ".lock") {
#ifdef _WIN32
  const HANDLE handle = CreateFileA(m_path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_HIDDEN, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    if (GetLastError() == ERROR_SHARING_VIOLATION || GetLastError() == ERROR_DELETE_PENDING) {
      throw TakenByAnother(path + " is open in another program");
    }
    throw std::runtime_error("nothing can be written next to " + path);
  }
  m_handle = reinterpret_cast<intptr_t>(handle);
#else
  const int file = open(m_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (file < 0) {
    throw std::runtime_error("nothing can be written next to " + path);
  }
  // The one who has just let it go could delete the file between the opening and the locking
  struct stat ours {}, there {};
  if (flock(file, LOCK_EX | LOCK_NB) != 0 || fstat(file, &ours) != 0 || stat(m_path.c_str(), &there) != 0 || ours.st_ino != there.st_ino) {
    close(file);
    throw TakenByAnother(path + " is open in another program");
  }
  m_handle = file;
#endif
}

OnlyOne::OnlyOne(OnlyOne&& other) noexcept : m_path(std::move(other.m_path)), m_handle(std::exchange(other.m_handle, -1)) {}

OnlyOne& OnlyOne::operator=(OnlyOne&& other) noexcept {
  if (this != &other) {
    release();
    m_path = std::move(other.m_path);
    m_handle = std::exchange(other.m_handle, -1);
  }
  return *this;
}

void OnlyOne::release() noexcept {
  if (m_handle == -1) {
    return;
  }
#ifdef _WIN32
  CloseHandle(reinterpret_cast<HANDLE>(m_handle));
#else
  unlink(m_path.c_str());
  close(static_cast<int>(m_handle));
#endif
  m_handle = -1;
}

}
