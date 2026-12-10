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
#include "Basics/Guarded.h"

namespace arangodb::rbac {

struct SimpleHashMap : HashMap {
  using Map = std::unordered_map<Key, Entry>;

  SimpleHashMap(clock::IClock& clock, HashMap::Timings timings, size_t maxItems)
      : _clock{clock}, _timings{timings}, _maxItems{maxItems} {}
  SimpleHashMap(std::unordered_map<Key, HashMap::Entry> map,
                clock::IClock& clock, HashMap::Timings timings, size_t maxItems)
      : _map{std::move(map)},
        _clock{clock},
        _timings{timings},
        _maxItems{maxItems} {}
  auto get(KeyView const& key) -> std::optional<bool> override {
    return _map.doUnderLock([&](Map& map) -> std::optional<bool> {
      auto iter = map.find(key);
      if (iter == map.end()) {
        return std::nullopt;
      }
      auto& entry = iter->second;
      auto const now = _clock.now();
      if (not _timings.isAlive(entry.created, now)) {
        return std::nullopt;
      }
      entry.lastUsed = now;
      return entry.value;
    });
  }
  auto put(KeyView const& key, bool value) -> void override {
    _map.doUnderLock([&](Map& map) {
      auto const now = _clock.now();
      auto const iter = map.find(key);
      if (iter == map.end()) {
        if (map.size() >= _maxItems) {
          // full: the item is not stored, garbage collection makes room
          return;
        }
        // only a new item needs a key that owns its strings
        map.emplace(key.toKey(), HashMap::Entry{value, now, now});
      } else {
        iter->second = HashMap::Entry{value, now, now};
      }
    });
  }
  auto allRefreshableKeys() -> std::vector<Key> override {
    auto result = std::vector<Key>{};
    auto const now = _clock.now();
    for (auto const& [key, entry] : _map.copy()) {
      if (_timings.isRefreshable(entry.created, entry.lastUsed, now)) {
        result.emplace_back(key);
      }
    }
    return result;
  }
  auto gc() -> size_t override {
    return _map.doUnderLock([&](Map& map) {
      auto const now = _clock.now();
      return std::erase_if(map, [&](const auto& item) {
        return not _timings.isAlive(item.second.created, now);
      });
    });
  }
  auto size() -> size_t override {
    return _map.doUnderLock([&](Map& map) { return map.size(); });
  }
  Guarded<Map> _map;
  clock::IClock& _clock;
  HashMap::Timings _timings;
  size_t _maxItems;
};

}  // namespace arangodb::rbac
