// A file that is read and written at any place and can be pushed down to the disk itself.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace CryptoNote {

class BlockFile {
public:
  explicit BlockFile(const std::filesystem::path& path);
  ~BlockFile();
  BlockFile(const BlockFile&) = delete;
  BlockFile& operator=(const BlockFile&) = delete;

  uint64_t size() const;
  // Exactly so many bytes, otherwise throws
  std::string read(uint64_t offset, size_t bytes) const;
  void write(uint64_t offset, std::string_view data);
  // Returns after the data has reached the disk, not the memory of the system
  void flush();

private:
#ifdef _WIN32
  void* m_file;
#else
  int m_file;
#endif
};

}
