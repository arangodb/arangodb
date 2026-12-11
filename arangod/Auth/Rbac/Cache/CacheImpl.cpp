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

#include "Auth/Rbac/Cache/CacheImpl.h"
#include "Futures/Utilities.h"

namespace arangodb::rbac {

namespace {}  // namespace

auto CacheImpl::lookup(JwtToken const& token, RequestItems const& items)
    -> ResultT<std::vector<bool>> {
  // results will include request responses in same order
  auto results = std::vector<bool>{};
  results.resize(items.items.size());

  // ask cache
  auto backendRequests = RequestItems{};
  // remember position of request to put response later at the right position in
  // results
  auto backendRequestPositions = std::vector<size_t>{};
  auto count = size_t{0};
  for (auto const& item : items.items) {
    auto const cached =
        _map->get(KeyView{token.jwtToken, item.action, item.resource});
    if (cached.has_value()) {
      results[count] = cached.value();
    } else {
      backendRequests.items.emplace_back(item);
      backendRequestPositions.emplace_back(count);
    }
    count++;
  }
  if (backendRequests.items.size() == 0) {
    return results;
  }

  // request backend for remaining items
  auto backendResults =
      requestBackendAndFillCache(token, backendRequests.items);
  if (not backendResults.ok()) {
    return backendResults.result();
  }
  auto value = backendResults.get();
  count = 0;
  for (auto const& allowed : value) {
    results[backendRequestPositions[count]] = allowed;
    count++;
  }
  return results;
}

auto CacheImpl::refresh() -> async<size_t> {
  // group refreshable keys by token
  auto requestsPerToken =
      std::unordered_map<std::string, std::vector<RequestItem>>{};
  for (auto const& key : _map->allRefreshableKeys()) {
    requestsPerToken[key.token].emplace_back(
        RequestItem{.action = key.action, .resource = key.resource});
  }

  // send all requests before waiting for the first response
  auto responses =
      std::vector<futures::Future<ResultT<Backend::EvaluateResponseMany>>>{};
  responses.reserve(requestsPerToken.size());
  for (auto const& [token, items] : requestsPerToken) {
    responses.emplace_back(
        _backend->evaluateTokenMany(JwtToken{token}, RequestItems{items}));
  }

  auto updateCount = size_t{0};
  auto count = size_t{0};
  for (auto const& [token, items] : requestsPerToken) {
    auto const response = co_await std::move(responses[count]);
    auto const results =
        fillCache(JwtToken{token}, requestsPerToken[token], response);
    count++;
    if (not results.ok()) {
      continue;
    }
    updateCount += results.get().size();
  }
  co_return updateCount;
}

auto CacheImpl::requestBackendAndFillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests)
    -> ResultT<std::vector<bool>> {
  return fillCache(
      token, requests,
      _backend->evaluateTokenManySync(token, RequestItems{requests}));
}

auto CacheImpl::fillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests,
    ResultT<Backend::EvaluateResponseMany> const& response)
    -> ResultT<std::vector<bool>> {
  if (!response.ok()) {
    return response.result();
  }
  if (response.get().items.size() != requests.size()) {
    return Result{TRI_ERROR_INTERNAL,
                  std::format("Failed to get all permission responses for {}",
                              inspection::json(requests))};
  }

  auto results = std::vector<bool>{};
  auto count = 0;
  for (auto const& item : response.get().items) {
    auto request = requests[count];
    auto allowed = item.effect == Backend::Effect::Allow ? true : false;
    _map->put(KeyView{token.jwtToken, request.action, request.resource},
              allowed);
    results.emplace_back(allowed);
    count++;
  }
  return results;
}

/////////////////////////////////////////////////////////////////

auto CacheImplFuture::lookup(JwtToken const& token, RequestItems const& items)
    -> ResultT<std::vector<bool>> {
  // results will include request responses in same order
  auto results = std::vector<bool>{};
  results.resize(items.items.size());

  // ask cache
  auto backendRequests = RequestItems{};
  // remember position of request to put response later at the right position in
  // results
  auto backendRequestPositions = std::vector<size_t>{};
  auto count = size_t{0};
  for (auto const& item : items.items) {
    auto cached =
        _map->get(KeyView{token.jwtToken, item.action, item.resource});
    if (cached.has_value()) {
      results[count] = std::move(cached).value().waitAndGet();
    } else {
      backendRequests.items.emplace_back(item);
      backendRequestPositions.emplace_back(count);
    }
    count++;
  }
  if (backendRequests.items.size() == 0) {
    return results;
  }

  // request backend for remaining items
  auto backendResults =
      requestBackendAndFillCache(token, backendRequests.items);
  if (not backendResults.ok()) {
    return backendResults.result();
  }
  auto value = backendResults.get();
  count = 0;
  for (auto const& allowed : value) {
    results[backendRequestPositions[count]] = allowed;
    count++;
  }
  return results;
}

auto CacheImplFuture::refresh() -> async<size_t> {
  // group refreshable keys by token
  auto requestsPerToken =
      std::unordered_map<std::string, std::vector<RequestItem>>{};
  for (auto const& key : _map->allRefreshableKeys()) {
    requestsPerToken[key.token].emplace_back(
        RequestItem{.action = key.action, .resource = key.resource});
  }

  // send all requests before waiting for the first response
  auto responses =
      std::vector<futures::Future<ResultT<Backend::EvaluateResponseMany>>>{};
  responses.reserve(requestsPerToken.size());
  for (auto const& [token, items] : requestsPerToken) {
    responses.emplace_back(
        _backend->evaluateTokenMany(JwtToken{token}, RequestItems{items}));
  }

  auto updateCount = size_t{0};
  auto count = size_t{0};
  for (auto const& [token, items] : requestsPerToken) {
    auto const response = co_await std::move(responses[count]);
    auto const results =
        fillCache(JwtToken{token}, requestsPerToken[token], response);
    count++;
    if (not results.ok()) {
      continue;
    }
    updateCount += results.get().size();
  }
  co_return updateCount;
}

auto CacheImplFuture::requestBackendAndFillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests)
    -> ResultT<std::vector<bool>> {
  return fillCache(
      token, requests,
      _backend->evaluateTokenManySync(token, RequestItems{requests}));
}

auto CacheImplFuture::fillCache(
    JwtToken const& token, std::vector<RequestItem> const& requests,
    ResultT<Backend::EvaluateResponseMany> const& response)
    -> ResultT<std::vector<bool>> {
  if (!response.ok()) {
    return response.result();
  }
  if (response.get().items.size() != requests.size()) {
    return Result{TRI_ERROR_INTERNAL,
                  std::format("Failed to get all permission responses for {}",
                              inspection::json(requests))};
  }

  auto results = std::vector<bool>{};
  auto count = 0;
  for (auto const& item : response.get().items) {
    auto request = requests[count];
    auto allowed = item.effect == Backend::Effect::Allow ? true : false;
    results.emplace_back(allowed);
    // add future of evaluateTokenMany
    _map->put(KeyView{{token.jwtToken, request.action, request.resource}},
              futures::makeFuture<bool>(std::move(allowed)));
    count++;
  }
  return results;
}

}  // namespace arangodb::rbac
