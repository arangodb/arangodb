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
#include "Auth/Rbac/Backend.h"
#include "Auth/Rbac/HashMap.h"
#include "Auth/Rbac/RequestItem.h"
#include "Futures/Promise.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Mocks/TestLogger.h"

#include <gtest/gtest.h>

namespace arangodb::rbac {

namespace {

/**
 * Backend that answers every request with a preset response
 *
 * Records how often and with which arguments it was called.
 */
struct MockBackend : Backend {
  MockBackend() = default;
  explicit MockBackend(ResultT<EvaluateResponseMany> nextResponse)
      : _nextResponse{std::move(nextResponse)} {}
  auto evaluateTokenManyImpl(JwtToken const& token, RequestItems const& items,
                             transaction::MethodsApi api)
      -> futures::Future<ResultT<EvaluateResponseMany>> override {
    calls++;
    lastToken = token;
    lastRequest = items;
    co_return _nextResponse;
  }

  auto setNextResponse(ResultT<EvaluateResponseMany> nextResponse) -> void {
    _nextResponse = std::move(nextResponse);
  }
  size_t calls = 0;
  JwtToken lastToken;
  RequestItems lastRequest;

 private:
  ResultT<EvaluateResponseMany> _nextResponse;
};

/**
 * Converts an async to a future, such that a test can wait for its result
 */
template<typename T>
auto asFuture(async<T> awaited) -> futures::Future<T> {
  co_return co_await std::move(awaited);
}

/**
 * Backend that only answers a request when the test tells it to
 *
 * Requests are answered in the test via the promises, in the order in which
 * the requests arrived.
 */
struct DeferredBackend : Backend {
  auto evaluateTokenManyImpl(JwtToken const& token, RequestItems const& items,
                             transaction::MethodsApi api)
      -> futures::Future<ResultT<EvaluateResponseMany>> override {
    return promises.emplace_back().getFuture();
  }

  std::vector<futures::Promise<ResultT<EvaluateResponseMany>>> promises;
};

/**
 * Hash map without any notion of time
 *
 * Items never expire, the refreshable keys and the gc count are whatever the
 * test defines. The test can also make it drop all items it is asked to put.
 */
struct MockHashMap : HashMap {
  MockHashMap() = default;
  explicit MockHashMap(std::unordered_map<Key, bool> items)
      : items{std::move(items)} {}
  MockHashMap(std::unordered_map<Key, bool> items,
              std::vector<Key> refreshableKeys)
      : items{std::move(items)}, refreshableKeys{std::move(refreshableKeys)} {}
  auto get(KeyView const& key) -> std::optional<bool> override {
    auto const iter = items.find(key);
    if (iter == items.end()) {
      return std::nullopt;
    }
    return iter->second;
  }
  auto put(KeyView const& key, bool value) -> void override {
    if (storesItems) {
      items.insert_or_assign(key.toKey(), value);
    }
  }
  auto allRefreshableKeys() -> std::vector<Key> override {
    return refreshableKeys;
  }
  auto size() -> size_t override { return items.size(); }
  auto gc() -> size_t override { return nextGcCount; }

  std::unordered_map<Key, bool> items;
  std::vector<Key> refreshableKeys;
  size_t nextGcCount = 0;
  bool storesItems = true;
};

/**
 * Creates a backend response with one item per given bool (true = allowed)
 */
auto respondWith(std::vector<bool> responds) -> Backend::EvaluateResponseMany {
  auto out = std::vector<Backend::ResponseItem>{};
  for (auto const& isAllowed : responds) {
    out.emplace_back(
        isAllowed ? Backend::ResponseItem{.effect = Backend::Effect::Allow}
                  : Backend::ResponseItem{.effect = Backend::Effect::Deny});
  }
  return Backend::EvaluateResponseMany{
      {Backend::Effect::Allow, ""},  // irrelevant
      out};
}

// lookup

TEST(RbacCacheTest, lookup_returns_allowed_item_from_hash_map) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, true}});
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({true})));
  EXPECT_EQ(backendPtr->calls, 0);
}

TEST(RbacCacheTest, lookup_returns_denied_item_from_hash_map) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, false}});
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({false})));
  EXPECT_EQ(backendPtr->calls, 0);
}

TEST(RbacCacheTest, lookup_uses_token_action_and_resource_as_key) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, false}});
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"other_token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:write",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_EQ(backendPtr->calls, 2);
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:database"}}})
                   .ok());
  EXPECT_EQ(backendPtr->calls, 3);
  EXPECT_TRUE(cache
                  .lookup(JwtToken{"token"},
                          RequestItems{.items = {RequestItem{
                                           .action = "db:read",
                                           .resource = "db:collection"}}})
                  .ok());
  EXPECT_EQ(backendPtr->calls, 3);  // no additional call
}

TEST(RbacCacheTest, lookup_queries_backend_for_allowed_item_not_in_hash_map) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto cache = CacheImpl(std::move(backend), std::make_unique<MockHashMap>());
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({true})));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection"}}}));
}

TEST(RbacCacheTest, lookup_queries_backend_for_denied_item_not_in_hash_map) {
  auto backend = std::make_unique<MockBackend>(respondWith({false}));
  auto backendPtr = backend.get();
  auto cache = CacheImpl(std::move(backend), std::make_unique<MockHashMap>());
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({false})));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection"}}}));
}

TEST(RbacCacheTest, lookup_puts_backend_response_into_hash_map) {
  auto backend = std::make_unique<MockBackend>(respondWith({false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>();
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // first lookup requests the backend and saves result in hash map
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, false}}));

  // second lookup finds the item in the hash map
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({false})));
  EXPECT_EQ(backendPtr->calls, 1);  // no additional call
}

TEST(RbacCacheTest, lookup_queries_backend_only_for_items_not_in_hash_map) {
  auto backend = std::make_unique<MockBackend>(respondWith({false, true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, false}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:write",
                                             .resource = "db:database"},
                                 RequestItem{.action = "db:read",
                                             .resource = "db:collection"},
                                 RequestItem{.action = "db:read",
                                             .resource = "db:collection2"}}}),
      (ResultT<std::vector<bool>>::success({false, false, true})));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:write",
                                          .resource = "db:database"},
                              RequestItem{.action = "db:read",
                                          .resource = "db:collection2"}}}));
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:write", "db:database"}, false},
                {Key{"token", "db:read", "db:collection"}, false},
                {Key{"token", "db:read", "db:collection2"}, true}}));
}

TEST(RbacCacheTest, lookup_errors_when_backend_fails) {
  auto hashMap = std::make_unique<MockHashMap>();
  auto hashMapPtr = hashMap.get();
  auto cache =
      CacheImpl(std::make_unique<MockBackend>(Result{TRI_ERROR_INTERNAL}),
                std::move(hashMap));
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_EQ(hashMapPtr->items, (std::unordered_map<Key, bool>{}));
}

TEST(RbacCacheTest,
     lookup_errors_when_backend_responds_with_not_correct_amount_of_items) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>();
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  backendPtr->setNextResponse(respondWith({true, true}));  // too many items
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_EQ(hashMapPtr->items, (std::unordered_map<Key, bool>{}));

  backendPtr->setNextResponse(respondWith({}));  // too few items
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_EQ(hashMapPtr->items, (std::unordered_map<Key, bool>{}));
}

TEST(RbacCacheTest, lookup_without_items_does_not_query_backend) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto cache = CacheImpl(std::move(backend), std::make_unique<MockHashMap>());
  EXPECT_EQ(cache.lookup(JwtToken{"token"}, RequestItems{}),
            (ResultT<std::vector<bool>>::success({})));
  EXPECT_EQ(backendPtr->calls, 0);
}

TEST(RbacCacheTest,
     lookup_errors_when_backend_fails_even_if_some_items_are_in_hash_map) {
  auto backend = std::make_unique<MockBackend>(Result{TRI_ERROR_INTERNAL});
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, false}});
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_FALSE(
      cache
          .lookup(JwtToken{"token"},
                  RequestItems{
                      .items = {RequestItem{.action = "db:read",
                                            .resource = "db:collection"},
                                RequestItem{.action = "db:read",
                                            .resource = "db:collection2"}}})
          .ok());
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection2"}}}));
}

TEST(RbacCacheTest,
     lookup_queries_backend_again_if_hash_map_did_not_store_item) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>();
  hashMap->storesItems = false;
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // answered correctly although the hash map does not store the item
  backendPtr->setNextResponse(respondWith({true}));
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({true})));
  EXPECT_EQ(backendPtr->calls, 1);

  // same lookup queries the backend again and gets its current response
  backendPtr->setNextResponse(respondWith({false}));
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::vector<bool>>::success({false})));
  EXPECT_EQ(backendPtr->calls, 2);
}

// refresh

TEST(RbacCacheTest, refresh_does_not_query_backend_without_refreshable_keys) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, false}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 0);
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, false}}));
}

TEST(RbacCacheTest, refresh_updates_refreshable_item_with_backend_response) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "db:read", "db:collection"}, false}},
      std::vector<Key>{Key{"token", "db:read", "db:collection"}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 1);
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection"}}}));
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, true}}));
}

TEST(RbacCacheTest, refresh_queries_backend_only_for_refreshable_items) {
  auto backend = std::make_unique<MockBackend>(respondWith({true, false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "A", "db:collection"}, false},
          {Key{"token", "B", "db:collection"}, false},  // not refreshable
          {Key{"token", "C", "db:collection"}, true}},
      std::vector<Key>{Key{"token", "A", "db:collection"},
                       Key{"token", "C", "db:collection"}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(),
            2);                     // items A and C are refreshed
  EXPECT_EQ(backendPtr->calls, 1);  // one query for both items
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{
          .items = {RequestItem{.action = "A", .resource = "db:collection"},
                    RequestItem{.action = "C", .resource = "db:collection"}}}));
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "A", "db:collection"}, true},
                {Key{"token", "B", "db:collection"}, false},
                {Key{"token", "C", "db:collection"}, false}}));
}

TEST(RbacCacheTest, refresh_queries_backend_once_per_token) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "db:read", "db:collection"}, false},
          {Key{"other_token", "db:read", "db:collection"}, false}},
      std::vector<Key>{Key{"token", "db:read", "db:collection"},
                       Key{"other_token", "db:read", "db:collection"}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 2);
  EXPECT_EQ(backendPtr->calls, 2);
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, true},
                {Key{"other_token", "db:read", "db:collection"}, true}}));
}

TEST(RbacCacheTest,
     refresh_ignores_backend_responses_with_not_correct_amount_of_items) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "db:read", "db:collection"}, false}},
      std::vector<Key>{Key{"token", "db:read", "db:collection"}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  backendPtr->setNextResponse(respondWith({true, true}));  // too many items
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried

  backendPtr->setNextResponse(respondWith({}));  // too few items
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 2);  // is queried

  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, false}}));
}

TEST(RbacCacheTest, refresh_ignores_faulty_backend_responses) {
  auto backend = std::make_unique<MockBackend>(Result{TRI_ERROR_INTERNAL});
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "db:read", "db:collection"}, false}},
      std::vector<Key>{Key{"token", "db:read", "db:collection"}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, false}}));
}

TEST(
    RbacCacheTest,
    refresh_updates_remaining_items_when_one_of_several_backend_request_fails) {
  // one response item: correct amount for token, too few for other_token
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "A", "db:collection"}, false},
          {Key{"other_token", "A", "db:collection"}, false},
          {Key{"other_token", "B", "db:collection"}, false}},
      std::vector<Key>{Key{"token", "A", "db:collection"},
                       Key{"other_token", "A", "db:collection"},
                       Key{"other_token", "B", "db:collection"}});
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(),
            1);                     // only item of token is refreshed
  EXPECT_EQ(backendPtr->calls, 2);  // is queried for both tokens
}

TEST(RbacCacheTest, refresh_does_not_wait_for_backend_responses) {
  auto backend = std::make_unique<DeferredBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<MockHashMap>(
      std::unordered_map<Key, bool>{
          {Key{"token", "db:read", "db:collection"}, false},
          {Key{"other_token", "db:read", "db:collection"}, false}},
      std::vector<Key>{Key{"token", "db:read", "db:collection"},
                       Key{"other_token", "db:read", "db:collection"}});
  auto hashMapPtr = hashMap.get();
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // returns although the backend did not respond yet, requests for both
  // tokens are already sent
  auto refreshed = asFuture(cache.refresh());
  EXPECT_FALSE(refreshed.isReady());
  EXPECT_EQ(backendPtr->promises.size(), 2);
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, false},
                {Key{"other_token", "db:read", "db:collection"}, false}}));

  // backend responds, starting with the request that was sent last
  backendPtr->promises[1].setValue(
      ResultT<Backend::EvaluateResponseMany>::success(respondWith({true})));
  EXPECT_FALSE(refreshed.isReady());
  backendPtr->promises[0].setValue(
      ResultT<Backend::EvaluateResponseMany>::success(respondWith({true})));

  EXPECT_TRUE(refreshed.isReady());
  EXPECT_EQ(std::move(refreshed).waitAndGet(), 2);
  EXPECT_EQ(hashMapPtr->items,
            (std::unordered_map<Key, bool>{
                {Key{"token", "db:read", "db:collection"}, true},
                {Key{"other_token", "db:read", "db:collection"}, true}}));
}

// gc and size

TEST(RbacCacheTest, gc_returns_number_of_items_deleted_by_hash_map) {
  auto hashMap = std::make_unique<MockHashMap>();
  hashMap->nextGcCount = 3;
  auto cache = CacheImpl(std::make_unique<MockBackend>(), std::move(hashMap));
  EXPECT_EQ(cache.gc(), 3);
}

TEST(RbacCacheTest, size_is_number_of_items_in_hash_map) {
  auto cache =
      CacheImpl(std::make_unique<MockBackend>(),
                std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
                    {Key{"token", "A", "db:collection"}, true},
                    {Key{"token", "B", "db:collection"}, false}}));
  EXPECT_EQ(cache.size(), 2);
}

// logging of cache hits as access control security events

class RbacCacheLoggingTest : public ::testing::Test {
 protected:
  RbacCacheLoggingTest() {
    appender->setLogLevel(Logger::AUTHORIZATION, LogLevel::DEBUG);
    _testLogger.restart(/*useJson*/ false, appender);
    Logger::AUTHORIZATION.setLogLevel(LogLevel::DEBUG);
  }
  ~RbacCacheLoggingTest() override {
    Logger::AUTHORIZATION.setLogLevel(_oldLevel);
  }

  std::vector<std::string> collect() { return appender->take(); }

  LogLevel const _oldLevel = Logger::AUTHORIZATION.level();
  tests::ScopedTestLogger _testLogger;
  std::shared_ptr<tests::CapturingLogAppender> appender =
      std::make_shared<tests::CapturingLogAppender>();
};

TEST_F(RbacCacheLoggingTest, allowed_cache_hit_is_logged) {
  auto cache =
      CacheImpl(std::make_unique<MockBackend>(),
                std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
                    {Key{"token", "db:read", "db:collection"}, true}}));
  std::ignore = cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authorization} "
                           "[arango-security-event-access-control] "
                           "RBAC cache hit: action 'db:read' on resource "
                           "'db:collection' allowed\n"});
}

TEST_F(RbacCacheLoggingTest, denied_cache_hit_is_logged) {
  auto cache =
      CacheImpl(std::make_unique<MockBackend>(),
                std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
                    {Key{"token", "db:write", "db:collection"}, false}}));
  std::ignore = cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:write",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authorization} "
                           "[arango-security-event-access-control,"
                           "arango-security-event-violations] "
                           "RBAC cache hit: action 'db:write' on resource "
                           "'db:collection' denied\n"});
}

TEST_F(RbacCacheLoggingTest, cache_miss_is_not_logged) {
  auto cache = CacheImpl(std::make_unique<MockBackend>(respondWith({true})),
                         std::make_unique<MockHashMap>());
  std::ignore = cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(collect(), std::vector<std::string>{});
}

TEST_F(RbacCacheLoggingTest, each_hit_of_a_batch_is_logged_but_no_miss) {
  auto cache =
      CacheImpl(std::make_unique<MockBackend>(respondWith({true})),
                std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
                    {Key{"token", "A", "db:collection"}, true},
                    {Key{"token", "C", "db:collection"}, false}}));
  std::ignore = cache.lookup(
      JwtToken{"token"},
      RequestItems{
          .items = {RequestItem{.action = "A", .resource = "db:collection"},
                    RequestItem{.action = "B", .resource = "db:collection"},
                    RequestItem{.action = "C", .resource = "db:collection"}}});
  EXPECT_EQ(collect(),
            (std::vector<std::string>{
                "{authorization} [arango-security-event-access-control] "
                "RBAC cache hit: action 'A' on resource 'db:collection' "
                "allowed\n",
                "{authorization} [arango-security-event-access-control,"
                "arango-security-event-violations] "
                "RBAC cache hit: action 'C' on resource 'db:collection' "
                "denied\n"}));
}

TEST_F(RbacCacheLoggingTest, cache_hit_does_not_log_the_token) {
  auto cache =
      CacheImpl(std::make_unique<MockBackend>(),
                std::make_unique<MockHashMap>(std::unordered_map<Key, bool>{
                    {Key{"secret-jwt", "db:read", "db:collection"}, true}}));
  std::ignore = cache.lookup(
      JwtToken{"secret-jwt"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  auto messages = collect();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(messages[0].find("secret-jwt"), std::string::npos);
}

}  // namespace

}  // namespace arangodb::rbac
