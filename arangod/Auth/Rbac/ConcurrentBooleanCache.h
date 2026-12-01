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

#include <atomic>
#include <chrono>
#include <concepts>
#include <shared_mutex>
#include <unordered_map>

namespace arangodb::rbac {

template<typename T>
concept Hashable = requires(T const& value) {
  { std::hash<T>{}(value) } -> std::convertible_to<std::size_t>;
};
template<typename T>
concept EqualComparable = requires(T const& left, T const& right) {
  { std::equal_to<T>{}(left, right) } -> std::convertible_to<bool>;
};

/**
   Shards the cache into NShards shards, each having its own shared mutex
 */
template<typename Key, std::size_t NShards>
requires Hashable<Key> && EqualComparable<Key>
struct ConcurrentBooleanCache {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  struct ValueSnapshot {
    bool value;
    TimePoint created;
  };
  auto get(Key& key) -> std::optional<ValueSnapshot> { return std::nullopt; }
  auto put(Key& key, bool value) -> void {}
  auto erase(Key& key) -> void{};
  auto lastUsed(Key& key) -> std::optional<TimePoint> { return std::nullopt; }

 private:
  struct Entry {
    std::atomic<std::int64_t> payload;  // combines value and created time-point
    std::atomic<TimePoint> last_used;
  };
  struct Shard {
    std::shared_mutex mutex;
    std::unordered_map<Key, Entry> map;
  };
  std::array<Shard, NShards> _shards;
};
}  // namespace arangodb::rbac
