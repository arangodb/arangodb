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
  SimpleHashMap(clock::IClock& clock) : _clock{clock} {}
  SimpleHashMap(std::unordered_map<Key, HashMap::Entry> map,
                clock::IClock& clock)
      : _map{std::move(map)}, _clock{clock} {}
  auto get(Key& key) -> std::optional<bool> override {
    return _map.doUnderLock(
        [&](std::unordered_map<Key, Entry>& map) -> std::optional<bool> {
          auto iter = map.find(key);
          if (iter == map.end()) {
            return std::nullopt;
          }
          auto& entry = iter->second;
          if (not entry.isAlive(_clock)) {
            return std::nullopt;
          }
          entry.lastUsed = _clock.now();
          return entry.value;
        });
  }
  auto put(Key& key, bool value) -> void override {
    _map.doUnderLock([&](std::unordered_map<Key, Entry>& map) {
      map.insert_or_assign(key,
                           HashMap::Entry{value, _clock.now(), _clock.now()});
    });
  }
  auto allRefreshableKeys() -> std::vector<Key> override {
    auto result = std::vector<Key>{};
    for (auto const& [key, entry] : _map.copy()) {
      if (entry.isRefreshable(_clock)) {
        result.emplace_back(key);
      }
    }
    return result;
  }
  auto gc() -> size_t override {
    return _map.doUnderLock([&](std::unordered_map<Key, Entry>& map) {
      return std::erase_if(map, [&](const auto& item) {
        auto const& [key, entry] = item;
        return not entry.isAlive(_clock);
      });
    });
  }
  auto size() -> size_t override {
    return _map.doUnderLock(
        [&](std::unordered_map<Key, Entry>& map) { return map.size(); });
  }
  Guarded<std::unordered_map<Key, Entry>> _map;
  clock::IClock& _clock;
};

}  // namespace arangodb::rbac
