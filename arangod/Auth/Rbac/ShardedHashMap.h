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

#include <atomic>
#include <chrono>
#include <concepts>
#include <shared_mutex>
#include <unordered_map>

namespace arangodb::rbac {

/**
   Shards the cache into NShards shards, each having its own shared mutex
 */
template<std::size_t NShards>
struct ShardedHashMap : HashMap {
 public:
  // TODO returns std::optional<futures::Future<ValueSnapshot>>
  //      - start of future: get timepoint for created
  //      - we always request several values, have to create a future for each
  //        value
  //      - probably have to use std::shared_ptr for payload
  auto get(Key& key) -> std::optional<ValueSnapshot> override {
    return std::nullopt;
  }
  // TODO put(Key, futures::Future<ValueSnapshot>)
  auto put(Key& key, bool value) -> void override {}
  auto erase(Key& key) -> void override {};
  auto lastUsed(Key& key) -> std::optional<clock::TimePoint> override {
    return std::nullopt;
  }
  auto allTimings() -> std::unordered_map<Key, Timings> override { return {}; };
  auto size() -> size_t override { return 0; }
  auto deleteItemsAliveFor(clock::Duration) -> size_t override { return 0; }

 private:
  struct Entry {
    std::atomic<std::int64_t> payload;  // combines value and created time-point
    std::atomic<clock::TimePoint> last_used;
  };
  struct Shard {
    std::shared_mutex mutex;
    std::unordered_map<Key, Entry> map;
  };
  std::array<Shard, NShards> _shards;
};
}  // namespace arangodb::rbac
