////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
///
/// Licensed under the Business Source License 1.1 (the "License");
/// you may not use this file except in compliance with the License.
/// You may obtain a copy of the License at
///
///     https://github.com/arangodb/arangodb/blob/devel/LICENSE
///
/// Unless required by applicable law or agreed to in writing, software
/// distributed under the License is distributed on an "AS IS" BASIS,
/// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
/// See the License for the specific language governing permissions and
/// limitations under the License.
///
/// Copyright holder is ArangoDB GmbH, Cologne, Germany
///
////////////////////////////////////////////////////////////////////////////////
#pragma once

#include "Auth/Rbac/HashMap.h"

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace arangodb::rbac {

/**
 * Packs value and creation time of an item into one integer
 *
 * The lowest bit holds the value, the other bits the creation time. Both can
 * therefore be exchanged together with one atomic store.
 */
inline auto encodePayload(HashMap::ValueSnapshot const& snapshot) noexcept
    -> std::int64_t {
  return (static_cast<std::int64_t>(snapshot.created.time_since_epoch().count())
          << 1) |
         (snapshot.value ? 1 : 0);
}

/**
 * Unpacks value and creation time of an item from a payload
 *
 * Inverse of encodePayload.
 */
inline auto decodePayload(std::int64_t payload) noexcept
    -> HashMap::ValueSnapshot {
  return HashMap::ValueSnapshot{
      .value = (payload & 1) == 1,
      .created = clock::TimePoint{clock::Duration{payload >> 1}}};
}

/**
 * Hash map that is split into numShards shards, each with its own shared mutex
 *
 * Requesting an item and updating an existing item only need a shared lock on
 * one shard, because item fields are atomic. Adding a new item and garbage
 * collection need an exclusive lock on one shard at a time.
 *
 *   auto clock = clock::SteadyClock{};
 *   auto hashMap =
 *       ShardedHashMap<64>{clock, HashMap::Timings::fromLifetime(60s), 1000};
 *   hashMap.put(Key{"token", "db:read", "db:collection"}, true);
 *   hashMap.get(Key{"token", "db:read", "db:collection"});  // true
 *
 * The hash map stores at most the given maximal number of items. When it is
 * full, new items are not stored until garbage collection has deleted expired
 * items.
 *
 * numShards has to be a power of two. The clock has to outlive the hash map.
 */
template<std::size_t numShards>
struct ShardedHashMap : HashMap {
  static_assert(std::has_single_bit(numShards),
                "number of shards has to be a power of two");

  ShardedHashMap(clock::IClock& clock, HashMap::Timings timings,
                 size_t maxItems)
      : _clock{clock}, _timings{timings}, _maxItems{maxItems} {}
  ShardedHashMap(std::unordered_map<Key, HashMap::Entry> const& entries,
                 clock::IClock& clock, HashMap::Timings timings,
                 size_t maxItems)
      : _clock{clock},
        _timings{timings},
        _maxItems{maxItems},
        _size{entries.size()} {
    for (auto const& [key, entry] : entries) {
      shardFor(std::hash<Key>{}(key))
          .map.try_emplace(key,
                           encodePayload(HashMap::ValueSnapshot{
                               .value = entry.value, .created = entry.created}),
                           entry.lastUsed);
    }
  }

  auto get(KeyView const& key) -> std::optional<bool> override {
    auto& shard = shardFor(key.hash);
    auto const lock = std::shared_lock{shard.mutex};
    auto const iter = shard.map.find(key);
    if (iter == shard.map.end()) {
      return std::nullopt;
    }
    auto const now = _clock.now();
    auto const snapshot = decodePayload(iter->second.payload.load());
    if (not _timings.isAlive(snapshot.created, now)) {
      return std::nullopt;
    }
    iter->second.lastUsed.store(now);
    return snapshot.value;
  }

  auto put(KeyView const& key, bool value) -> void override {
    auto& shard = shardFor(key.hash);
    auto const now = _clock.now();
    auto const payload =
        encodePayload(HashMap::ValueSnapshot{.value = value, .created = now});
    {
      // an existing item is updated atomically, a shared lock is sufficient
      auto const lock = std::shared_lock{shard.mutex};
      auto const iter = shard.map.find(key);
      if (iter != shard.map.end()) {
        iter->second.payload.store(payload);
        iter->second.lastUsed.store(now);
        return;
      }
    }
    auto const lock = std::unique_lock{shard.mutex};
    auto const iter = shard.map.find(key);
    if (iter != shard.map.end()) {
      // another thread added the item in the meantime
      iter->second.payload.store(payload);
      iter->second.lastUsed.store(now);
      return;
    }
    if (not reserveItem()) {
      // full: the item is not stored, garbage collection makes room
      return;
    }
    // only a new item needs a key that owns its strings
    shard.map.try_emplace(key.toKey(), payload, now);
  }

  auto allRefreshableKeys() -> std::vector<Key> override {
    auto result = std::vector<Key>{};
    auto const now = _clock.now();
    for (auto& shard : _shards) {
      auto const lock = std::shared_lock{shard.mutex};
      for (auto const& [key, entry] : shard.map) {
        if (_timings.isRefreshable(decodePayload(entry.payload.load()).created,
                                   entry.lastUsed.load(), now)) {
          result.emplace_back(key);
        }
      }
    }
    return result;
  }

  auto size() -> size_t override { return _size.load(); }

  auto gc() -> size_t override {
    auto result = size_t{0};
    auto const now = _clock.now();
    for (auto& shard : _shards) {
      auto const lock = std::unique_lock{shard.mutex};
      auto const deleted = std::erase_if(shard.map, [&](auto const& item) {
        return not _timings.isAlive(
            decodePayload(item.second.payload.load()).created, now);
      });
      // Counted down while the shard is still locked: otherwise a deleted
      // item that is added again in the meantime is counted twice.
      _size.fetch_sub(deleted);
      result += deleted;
    }
    return result;
  }

 private:
  /**
   * Item whose fields can be changed while holding only a shared lock
   */
  struct AtomicEntry {
    AtomicEntry(std::int64_t payload, clock::TimePoint lastUsed)
        : payload{payload}, lastUsed{lastUsed} {}
    std::atomic<std::int64_t> payload;  // see encodePayload
    std::atomic<clock::TimePoint> lastUsed;
  };
  /**
   * Part of the hash map with its own lock
   *
   * Aligned to a cache line such that locking one shard does not slow down
   * its neighbours.
   */
  struct alignas(64) Shard {
    std::shared_mutex mutex;
    std::unordered_map<Key, AtomicEntry> map;
  };

  /**
   * Counts one more item if the hash map is not yet full
   *
   * Gives back false if the hash map is full, the item must then not be
   * added.
   */
  auto reserveItem() noexcept -> bool {
    auto size = _size.load();
    while (size < _maxItems) {
      if (_size.compare_exchange_weak(size, size + 1)) {
        return true;
      }
    }
    return false;
  }

  /**
   * Gives the shard that is responsible for a key with the given hash
   */
  auto shardFor(std::size_t hash) noexcept -> Shard& {
    if constexpr (numShards == 1) {
      return _shards[0];
    } else {
      // Fibonacci hashing: multiply to mix the hash and use as many of its
      // highest bits as are needed to number the shards. The lower bits are
      // already used by the map inside the shard.
      return _shards[(std::uint64_t{hash} * 0x9E3779B97F4A7C15ull) >>
                     (64 - std::countr_zero(numShards))];
    }
  }

  std::array<Shard, numShards> _shards;
  clock::IClock& _clock;
  HashMap::Timings _timings;
  size_t _maxItems;
  std::atomic<size_t> _size = 0;  // number of items in all shards
};

}  // namespace arangodb::rbac
