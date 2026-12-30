// A sorted table of keys and values on the disk, changed all at once or not at all.
#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace leveldb {
class Cache;
class DB;
class FilterPolicy;
}

namespace CryptoNote {

// Changes stay in memory until commit(), and commit() writes them as one record. Whatever happens to the power, after a
// restart the table is what it was at one of the commits. Not for several threads at once.
class KeyValueStore {
public:
  explicit KeyValueStore(const std::filesystem::path& folder);
  ~KeyValueStore();
  KeyValueStore(const KeyValueStore&) = delete;
  KeyValueStore& operator=(const KeyValueStore&) = delete;

  std::optional<std::string> get(std::string_view key) const;
  bool contains(std::string_view key) const { return get(key).has_value(); }
  void put(std::string key, std::string value);
  void erase(std::string key);

  // Keys in [from, to) in order, until the visitor returns false
  void visit(std::string_view from, std::string_view to, const std::function<bool(std::string_view key, std::string_view value)>& visitor) const;

  // What is changed after remember() can be taken back until forget(). Nothing may be committed between them.
  void remember();
  void takeBack();
  void forget();

  void commit();
  size_t pendingBytes() const { return m_pendingBytes; }

private:
  using Changes = std::map<std::string, std::optional<std::string>, std::less<>>;

  // How a key was before: another change, or nothing if there was none
  struct Former {
    std::string key;
    bool wasChanged;
    std::optional<std::string> value;
  };

  void change(std::string key, std::optional<std::string> value);

  // The order matters: the table uses the cache and the filter until it is closed.
  std::unique_ptr<leveldb::Cache> m_cache;
  std::unique_ptr<const leveldb::FilterPolicy> m_filter;
  std::unique_ptr<leveldb::DB> m_table;
  Changes m_changes;
  size_t m_pendingBytes = 0;
  bool m_isRemembering = false;
  std::vector<Former> m_former;
  size_t m_formerBytes = 0;
};

}
