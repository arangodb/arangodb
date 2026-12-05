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

auto CacheImpl::refresh() -> async<size_t> {
  // group by token
  auto itemsPerToken =
      std::unordered_map<std::string, std::vector<RequestItem>>{};
  for (auto const& key : _map->allRefreshableKeys()) {
    itemsPerToken[key.token].emplace_back(
        RequestItem{.action = key.action, .resource = key.resource});
  }

  // requests stay alive in this coroutine until all responses arrived
  auto requests = std::vector<std::pair<JwtToken, RequestItems>>{};
  requests.reserve(itemsPerToken.size());
  for (auto& [token, items] : itemsPerToken) {
    requests.emplace_back(JwtToken{token}, RequestItems{std::move(items)});
  }

  // send all requests before waiting for the first response
  auto responses =
      std::vector<futures::Future<ResultT<Backend::EvaluateResponseMany>>>{};
  responses.reserve(requests.size());
  for (auto const& [token, items] : requests) {
    responses.emplace_back(_backend->evaluateTokenMany(token, items));
  }

  auto updateCount = size_t{0};
  for (auto index = size_t{0}; index < requests.size(); index++) {
    auto const response = co_await std::move(responses[index]);
    auto const results = fillCache(requests[index].first,
                                   requests[index].second.items, response);
    if (not results.ok()) {
      // TODO ignore for now, not sure what is the best thing to do
      continue;
    }
    updateCount += results.get().size();
  }
  co_return updateCount;
}

auto CacheImpl::requestBackendAndFillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests)
    -> ResultT<std::unordered_map<RequestItem, bool>> {
  return fillCache(
      token, requests,
      _backend->evaluateTokenManySync(token, RequestItems{requests}));
}

auto CacheImpl::fillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests,
    ResultT<Backend::EvaluateResponseMany> const& response)
    -> ResultT<std::unordered_map<RequestItem, bool>> {
  if (!response.ok()) {
    return response.result();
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

    _map->put(Key{.token = token.jwtToken,
                  .action = request.action,
                  .resource = request.resource},
              allowed);
    results.emplace(request, allowed);
    count++;
  }
  return results;
}

}  // namespace arangodb::rbac
