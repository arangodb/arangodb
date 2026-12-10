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

#include "Auth/Rbac/Cache/HashMap.h"
#include "Auth/Rbac/Cache/Timings.h"
#include "Basics/Guarded.h"

namespace arangodb::rbac {

struct SimpleHashMap : HashMap {
 public:
  SimpleHashMap(clock::IClock& clock, Timings timings, size_t maxItems)
      : _clock{clock}, _timings{timings}, _maxItems{maxItems} {}
  auto get(KeyView const& key) -> std::optional<bool> override;
  auto put(KeyView const& key, bool value) -> void override;
  auto allRefreshableKeys() -> std::vector<Key> override;
  auto gc() -> size_t override;
  auto size() -> size_t override;

 private:
  struct Entry {
    bool value;
    clock::TimePoint created;
    clock::TimePoint lastUsed;
  };
  using Map = std::unordered_map<Key, Entry>;

  Guarded<Map> _map;
  clock::IClock& _clock;
  Timings _timings;
  size_t _maxItems;
};

}  // namespace arangodb::rbac
