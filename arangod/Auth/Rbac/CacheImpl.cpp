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
    if (cached.has_value() &&
        cached.value().created + kItemLifetime > _clock.now()) {
      results.emplace(item, cached.value().value);
    } else {
      backendRequests.items.emplace_back(item);
    }
  }
  if (backendRequests.items.size() == 0) {
    return results;
  }

  // TODO do this already silently
  auto backendResponse =
      _backend->evaluateTokenManySync(token, backendRequests);
  if (!backendResponse.ok()) {
    // transport or parse errors must be exceptions
    THROW_ARANGO_EXCEPTION(std::move(backendResponse).result());
  }
  auto count = 0;
  if (backendResponse.get().items.size() != backendRequests.items.size()) {
    // TODO is it correct to assume that inputsize == outputsize?
    return Result{TRI_ERROR_INTERNAL,
                  std::format("Failed to get all permission responses for {}",
                              inspection::json(backendRequests.items))};
  }
  for (auto const& item : backendResponse.get().items) {
    // TODO is it correct that responses are sorted the same way as requests?
    auto request = backendRequests.items[count];
    auto allowed = item.effect == Backend::Effect::Allow ? true : false;

    auto key = Key{.token = token.jwtToken,
                   .action = request.action,
                   .resource = request.resource};
    _map->put(key, allowed);
    results.emplace(backendRequests.items[count], allowed);
    count++;
  }
  return results;
}

auto CacheImpl::refresh() -> size_t {
  auto backendRequests =
      std::unordered_map<std::string, std::vector<RequestItem>>{};
  for (auto const& [key, timings] : _map->allTimings()) {
    if (
        // make sure that item is old enough to be refreshable
        _clock.now() >= timings.created + kItemEarliestRefresh &&
        // make sure that item was used after threshold
        timings.lastUsed >= timings.created + kItemRefreshWhenUsedAfter) {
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
  }
  if (backendRequests.size() == 0) {
    return 0;
  }

  [[maybe_unused]] auto updateCount = 0;
  for (auto const& [token, items] : backendRequests) {
    auto backendResponse =
        _backend->evaluateTokenManySync(JwtToken{token}, RequestItems{items});
    if (!backendResponse.ok()) {
      // TODO ignore for now, not sure what is the best thing to do
      continue;
      // THROW_ARANGO_EXCEPTION(std::move(backendResponse).result());
    }
    auto responseCount = 0;
    if (backendResponse.get().items.size() != items.size()) {
      continue;
      // TODO ignore for now, not sure what is the best thing to do
      // THROW_ARANGO_EXCEPTION(
      //     TRI_ERROR_INTERNAL,
      //     std::format("Failed to get all permission responses for
      //                 {} ",
      //                 inspection::json(backendRequests)));
    }
    for (auto const& item : backendResponse.get().items) {
      // TODO is it correct that responses are sorted the same way as requests?
      auto request = items[responseCount];
      auto allowed = item.effect == Backend::Effect::Allow ? true : false;
      auto key = Key{.token = token,
                     .action = request.action,
                     .resource = request.resource};
      _map->put(key, allowed);
      responseCount++;
    }
    updateCount += responseCount;
  }

  return updateCount;
}

}  // namespace arangodb::rbac
