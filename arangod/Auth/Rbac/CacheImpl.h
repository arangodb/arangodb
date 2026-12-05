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

#include "Auth/Rbac/Backend.h"
#include "Auth/Rbac/Cache.h"
#include "Auth/Rbac/HashMap.h"
#include "Auth/Rbac/Clock.h"

namespace arangodb::rbac {

struct CacheImpl : Cache {
 public:
  CacheImpl(std::unique_ptr<Backend> backend, std::unique_ptr<HashMap> map)
      : _backend{std::move(backend)}, _map{std::move(map)} {}
  auto lookup(JwtToken const& token, RequestItems const& items)
      -> ResultT<std::unordered_map<RequestItem, bool>> override;
  auto refresh() -> async<size_t> override;
  auto gc() -> size_t override { return _map->gc(); }
  auto size() -> size_t override { return _map->size(); }

 private:
  auto requestBackendAndFillCache(JwtToken const& token,
                                  std::vector<RequestItem> const& requests)
      -> ResultT<std::unordered_map<RequestItem, bool>>;
  /**
   * Saves the backend response for the given requests in the hash map
   *
   * Gives back the saved permission per request.
   */
  auto fillCache(JwtToken const& token,
                 std::vector<RequestItem> const& requests,
                 ResultT<Backend::EvaluateResponseMany> const& response)
      -> ResultT<std::unordered_map<RequestItem, bool>>;
  std::unique_ptr<Backend> _backend;
  std::unique_ptr<HashMap> _map;
};

}  // namespace arangodb::rbac
