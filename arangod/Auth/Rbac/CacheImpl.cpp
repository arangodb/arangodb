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

#include "Auth/Rbac/CacheImpl.h"

namespace arangodb::rbac {

auto CacheImpl::lookup(JwtToken const& token, RequestItems const& items)
    -> ResultT<std::unordered_map<RequestItem, bool>> {
  auto backendRequests = RequestItems{};
  auto results = std::unordered_map<RequestItem, bool>{};
  for (auto const& item : items.items) {
    auto key = Key{.token = token.jwtToken,
                   .action = item.action,
                   .resource = item.resource};
    auto cached = _map->get(key);
    if (cached.has_value()) {
      results.emplace(item, cached.value());
    } else {
      backendRequests.items.emplace_back(item);
    }
  }
  if (backendRequests.items.size() == 0) {
    return results;
  }

  // TODO do this already silently
  auto backendResults =
      requestBackendAndFillCache(token, backendRequests.items);
  if (not backendResults.ok()) {
    return backendResults.result();
  }
  auto value = backendResults.get();
  results.insert(value.begin(), value.end());
  return results;
}

auto CacheImpl::refresh() -> size_t {
  auto backendRequests =
      std::unordered_map<std::string, std::vector<RequestItem>>{};
  // group by token
  for (auto const& key : _map->allRefreshableKeys()) {
    auto existingRequests = backendRequests.find(key.token);
    if (existingRequests == backendRequests.end()) {
      backendRequests.emplace(
          key.token, std::vector<RequestItem>{RequestItem{
                         .action = key.action, .resource = key.resource}});
    } else {
      existingRequests->second.emplace_back(
          RequestItem{.action = key.action, .resource = key.resource});
    }
  }
  if (backendRequests.size() == 0) {
    return 0;
  }

  [[maybe_unused]] auto updateCount = 0;
  for (auto const& [token, items] : backendRequests) {
    auto backendResults = requestBackendAndFillCache(JwtToken{token}, items);
    if (not backendResults.ok()) {
      // TODO ignore for now, not sure what is the best thing to do
      continue;
    }
    updateCount += backendResults->size();
  }

  return updateCount;
}

auto CacheImpl::requestBackendAndFillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests)
    -> ResultT<std::unordered_map<RequestItem, bool>> {
  auto response =
      _backend->evaluateTokenManySync(token, RequestItems{requests});
  if (!response.ok()) {
    return std::move(response).result();
  }
  if (response.get().items.size() != requests.size()) {
    // TODO is it correct to assume that inputsize == outputsize?
    return Result{TRI_ERROR_INTERNAL,
                  std::format("Failed to get all permission responses for {}",
                              inspection::json(requests))};
  }

  auto results = std::unordered_map<RequestItem, bool>{};
  auto count = 0;
  for (auto const& item : response.get().items) {
    // TODO is it correct that responses are sorted the same way as requests?
    auto request = requests[count];
    auto allowed = item.effect == Backend::Effect::Allow ? true : false;

    auto key = Key{.token = token.jwtToken,
                   .action = request.action,
                   .resource = request.resource};
    _map->put(key, allowed);
    results.emplace(request, allowed);
    count++;
  }
  return results;
}

}  // namespace arangodb::rbac
