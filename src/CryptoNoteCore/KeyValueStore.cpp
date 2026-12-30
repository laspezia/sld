#include "KeyValueStore.h"

#include <stdexcept>

#include <leveldb/cache.h>
#include <leveldb/db.h>
#include <leveldb/filter_policy.h>
#include <leveldb/write_batch.h>

namespace CryptoNote {

namespace {

constexpr size_t CACHE_BYTES = 256 * 1024 * 1024;
constexpr size_t WRITE_BUFFER_BYTES = 64 * 1024 * 1024;
constexpr size_t RECORD_OVERHEAD = 96;  // a node of std::map with two strings, roughly

leveldb::Slice slice(std::string_view text) { return {text.data(), text.size()}; }
std::string_view view(const leveldb::Slice& text) { return {text.data(), text.size()}; }

void check(const leveldb::Status& status, const char* what) {
  if (!status.ok()) {
    throw std::runtime_error(std::string("The index of the chain: ") + what + ": " + status.ToString());
  }
}

}

KeyValueStore::KeyValueStore(const std::filesystem::path& folder) :
  m_cache(leveldb::NewLRUCache(CACHE_BYTES)), m_filter(leveldb::NewBloomFilterPolicy(10)) {
  leveldb::Options options;
  options.create_if_missing = true;
  options.paranoid_checks = true;
  options.compression = leveldb::kNoCompression;  // hashes and keys do not compress
  options.block_cache = m_cache.get();
  options.filter_policy = m_filter.get();
  options.write_buffer_size = WRITE_BUFFER_BYTES;
  options.max_file_size = 32 * 1024 * 1024;
  options.max_open_files = 500;

  leveldb::DB* table = nullptr;
  check(leveldb::DB::Open(options, folder.string(), &table), "cannot open");
  m_table.reset(table);
}

KeyValueStore::~KeyValueStore() = default;

std::optional<std::string> KeyValueStore::get(std::string_view key) const {
  const auto changed = m_changes.find(key);
  if (changed != m_changes.end()) {
    return changed->second;
  }
  std::string value;
  const leveldb::Status status = m_table->Get(leveldb::ReadOptions(), slice(key), &value);
  if (status.IsNotFound()) {
    return std::nullopt;
  }
  check(status, "cannot read");
  return value;
}

void KeyValueStore::put(std::string key, std::string value) { change(std::move(key), std::move(value)); }

void KeyValueStore::erase(std::string key) { change(std::move(key), std::nullopt); }

void KeyValueStore::change(std::string key, std::optional<std::string> value) {
  const size_t bytes = key.size() + (value ? value->size() : 0) + RECORD_OVERHEAD;
  const auto present = m_changes.find(key);
  if (m_isRemembering) {
    m_former.push_back({key, present != m_changes.end(), present != m_changes.end() ? present->second : std::nullopt});
  }
  if (present != m_changes.end()) {
    present->second = std::move(value);
  } else {
    m_changes.emplace(std::move(key), std::move(value));
    m_pendingBytes += bytes;
  }
}

void KeyValueStore::remember() {
  forget();
  m_isRemembering = true;
  m_formerBytes = m_pendingBytes;
}

void KeyValueStore::takeBack() {
  for (; !m_former.empty(); m_former.pop_back()) {
    Former& former = m_former.back();
    const auto place = m_changes.find(former.key);
    if (place == m_changes.end()) {
      continue;  // it was only going to be changed
    }
    if (former.wasChanged) {
      place->second = std::move(former.value);
    } else {
      m_changes.erase(place);
    }
  }
  m_pendingBytes = m_formerBytes;
  forget();
}

void KeyValueStore::forget() {
  m_isRemembering = false;
  m_former.clear();
}

void KeyValueStore::visit(std::string_view from, std::string_view to,
    const std::function<bool(std::string_view, std::string_view)>& visitor) const {
  leveldb::ReadOptions options;
  options.fill_cache = false;
  const std::unique_ptr<leveldb::Iterator> stored(m_table->NewIterator(options));
  stored->Seek(slice(from));
  auto changed = m_changes.lower_bound(from);

  for (;;) {
    const bool hasStored = stored->Valid() && view(stored->key()) < to;
    const bool hasChanged = changed != m_changes.end() && changed->first < to;
    if (!hasStored && !hasChanged) {
      break;
    }
    // The change wins over what is on the disk under the same key.
    if (hasChanged && (!hasStored || changed->first <= view(stored->key()))) {
      if (hasStored && changed->first == view(stored->key())) {
        stored->Next();
      }
      if (changed->second && !visitor(changed->first, *changed->second)) {
        return;
      }
      ++changed;
    } else {
      if (!visitor(view(stored->key()), view(stored->value()))) {
        return;
      }
      stored->Next();
    }
  }
  check(stored->status(), "cannot read");
}

void KeyValueStore::commit() {
  if (m_isRemembering) {
    throw std::logic_error("The index of the chain: a half of a change must not be written");
  }
  if (m_changes.empty()) {
    return;
  }
  leveldb::WriteBatch batch;
  for (const auto& [key, value] : m_changes) {
    if (value) {
      batch.Put(slice(key), slice(*value));
    } else {
      batch.Delete(slice(key));
    }
  }
  leveldb::WriteOptions options;
  options.sync = true;
  check(m_table->Write(options, &batch), "cannot write");
  m_changes.clear();
  m_pendingBytes = 0;
}

}
