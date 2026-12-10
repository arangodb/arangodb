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

#include <optional>
#include <vector>

namespace arangodb::rbac {

/**
 * Hash map that never stores anything
 *
 * Used to switch off caching: a cache with this hash map asks the backend on
 * every lookup.
 *
 *   auto hashMap = NoHashMap{};
 *   hashMap.put(Key{"token", "db:read", "db:collection"}, true);
 *   hashMap.get(Key{"token", "db:read", "db:collection"});  // std::nullopt
 */
// TODO make this work over all HashMap types
struct NoHashMap : HashMap<bool> {
  auto get(KeyView const&) -> std::optional<bool> override {
    return std::nullopt;
  }
  auto put(KeyView const&, bool) -> void override {}
  auto allRefreshableKeys() -> std::vector<Key> override { return {}; }
  auto size() -> size_t override { return 0; }
  auto gc() -> size_t override { return 0; }
};

}  // namespace arangodb::rbac
