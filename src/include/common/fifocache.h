#pragma once

#include "common/flat_map.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <stdexcept>

namespace aho_corasick {

template <typename key_t, typename value_t>
class FIFOCache {
 public:
  using Handle = uint64_t;

  FIFOCache(size_t max_size = 0) : max_size_(max_size) {}

  inline void Upsert(const key_t &key, const value_t &value) {
    auto it = item_map_.find(key);
    if (it != item_map_.end()) {
      it->second->value = value;
      return;
    }
    Fill(Reserve(), key, value);
  }

  inline auto Reserve() -> Handle {
    const Handle handle = next_handle_++;
    item_list_.push_front(Slot{handle, key_t{}, value_t{}, false});
    handle_map_[handle] = item_list_.begin();
    EvictOldest();
    return handle;
  }

  inline auto Take(const key_t &key, Handle &handle, value_t &value) -> bool {
    auto it = item_map_.find(key);
    if (it == item_map_.end()) { return false; }
    auto node = it->second;
    handle = node->handle;
    value = node->value;
    node->has_key = false;
    item_map_.erase(it);
    return true;
  }

  inline void Fill(Handle handle, const key_t &key, const value_t &value) {
    auto handle_it = handle_map_.find(handle);
    if (handle_it == handle_map_.end()) {
      // The slot was evicted or cleared while its match was in the delayed
      // queue. Handles are never reused, so there is nothing to fill.
      return;
    }
    auto node = handle_it->second;
    if (node->has_key) { item_map_.erase(node->key); }
    auto existing = item_map_.find(key);
    if (existing != item_map_.end() && existing->second != node) {
      existing->second->has_key = false;
    }
    node->key = key;
    node->value = value;
    node->has_key = true;
    item_map_[key] = node;
  }

  inline void Remove(Handle handle) {
    auto handle_it = handle_map_.find(handle);
    if (handle_it == handle_map_.end()) { return; }
    auto node = handle_it->second;
    if (node->has_key) { item_map_.erase(node->key); }
    handle_map_.erase(handle_it);
    item_list_.erase(node);
  }

  inline auto GetAndRemove(const key_t &key) -> value_t {
    auto it = item_map_.find(key);
    assert(it != item_map_.end());
    auto node = it->second;
    auto val = node->value;
    Remove(node->handle);
    return val;
  }

  inline auto Contain(const key_t &key) const { return item_map_.find(key) != item_map_.end(); }

  inline auto Size() const { return item_map_.size(); }

  // Empty the cache and give it a new capacity, keeping whatever the hash maps
  // have already allocated. Handle IDs stay monotonic across resets so a stale
  // delayed-queue entry cannot fill a slot belonging to a later text or row.
  inline void Reset(size_t max_size) {
    item_list_.clear();
    item_map_.clear();
    handle_map_.clear();
    max_size_ = max_size;
  }

 private:
  struct Slot {
    Handle handle;
    key_t key;
    value_t value;
    bool has_key;
  };

  using list_iterator_t = typename std::list<Slot>::iterator;

  inline void EvictOldest() {
    while (item_list_.size() > max_size_) {
      auto last = std::prev(item_list_.end());
      if (last->has_key) { item_map_.erase(last->key); }
      handle_map_.erase(last->handle);
      item_list_.pop_back();
    }
  }

  std::list<Slot> item_list_;
  ankerl::unordered_dense::map<key_t, list_iterator_t> item_map_;
  ankerl::unordered_dense::map<Handle, list_iterator_t> handle_map_;
  Handle next_handle_ = 0;
  size_t max_size_;
};

}  // namespace aho_corasick
