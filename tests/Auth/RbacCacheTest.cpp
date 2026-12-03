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
#include "Auth/Rbac/RequestItem.h"

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace arangodb::rbac {

struct MockBackend : Backend {
  MockBackend() = default;
  MockBackend(ResultT<EvaluateResponseMany> nextResponse)
      : _nextResponse{std::move(nextResponse)} {}
  auto evaluateTokenManyImpl(JwtToken const& token, RequestItems const& items,
                             transaction::MethodsApi api)
      -> futures::Future<ResultT<EvaluateResponseMany>> override {
    calls++;
    lastToken = token;
    lastRequest = items;
    co_return _nextResponse;
  }

  size_t calls = 0;
  JwtToken lastToken;
  RequestItems lastRequest;

 private:
  ResultT<EvaluateResponseMany> _nextResponse;
};

struct SimpleHashMap : HashMap {
  struct Entry {
    Entry(bool v, HashMap::TimePoint now = HashMap::Clock::now())
        : value{v}, created{now}, lastUsed{now} {}
    Entry(bool v, HashMap::TimePoint created, HashMap::TimePoint lastUsed)
        : value{v}, created{created}, lastUsed{lastUsed} {}
    bool value;
    HashMap::TimePoint created;
    HashMap::TimePoint lastUsed;
  };
  SimpleHashMap() = default;
  SimpleHashMap(std::unordered_map<Key, Entry> map) : _map{std::move(map)} {}
  auto get(Key& key) -> std::optional<ValueSnapshot> override {
    auto iter = _map.find(key);
    if (iter == _map.end()) {
      return std::nullopt;
    }
    auto& entry = iter->second;
    entry.lastUsed = HashMap::Clock::now();
    return ValueSnapshot{entry.value, entry.created};
  }
  auto put(Key& key, bool value) -> void override {
    _map.emplace(key, Entry{value});
  }
  auto erase(Key& key) -> void override { _map.erase(key); };
  auto lastUsed(Key& key) -> std::optional<TimePoint> override {
    auto iter = _map.find(key);
    if (iter == _map.end()) {
      return std::nullopt;
    }
    auto entry = iter->second;
    return entry.lastUsed;
  }
  std::unordered_map<Key, Entry> _map;
};

struct FixedClock : IClock {
  FixedClock(HashMap::TimePoint now) : _now{now} {}
  auto now() const -> HashMap::TimePoint override { return _now; }
  auto set(HashMap::TimePoint now) -> void { _now = now; }

  HashMap::TimePoint _now;
};

TEST(RbacCacheTest, lookup_returns_existing_allowed_cache_item) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{true}}});
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               true}})));
  EXPECT_EQ(backendPtr->calls, 0);
}

TEST(RbacCacheTest, lookup_returns_existing_denied_cache_item) {
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false}}});
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               false}})));
  EXPECT_EQ(backendPtr->calls, 0);
}

TEST(RbacCacheTest, key_components_are_distinctly_cached) {
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false}}});
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"other_token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:write",
                                            .resource = "db:collection"}}})
                   .ok());
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:database"}}})
                   .ok());
  EXPECT_TRUE(cache
                  .lookup(JwtToken{"token"},
                          RequestItems{.items = {RequestItem{
                                           .action = "db:read",
                                           .resource = "db:collection"}}})
                  .ok());
}

TEST(RbacCacheTest, queries_backend_for_non_existing_allowed_cache_item) {
  auto backend = std::make_unique<MockBackend>(Backend::EvaluateResponseMany{
      {Backend::Effect::Allow, ""}, {{.effect = Backend::Effect::Allow}}});
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>();
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               true}})));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection"}}}));
}

TEST(RbacCacheTest, queries_backend_for_non_existing_denied_cache_item) {
  auto backend = std::make_unique<MockBackend>(Backend::EvaluateResponseMany{
      {Backend::Effect::Allow, ""}, {{.effect = Backend::Effect::Deny}}});
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>();
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               false}})));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection"}}}));
}

TEST(RbacCacheTest, errors_when_item_non_existent_in_cache_nor_in_backend) {
  auto backend = std::make_unique<MockBackend>(
      Backend::EvaluateResponseMany{{Backend::Effect::Allow, ""}, {}});
  auto hashMap = std::make_unique<SimpleHashMap>();
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
}

TEST(RbacCacheTest, caches_backend_response_for_next_lookup) {
  auto backend = std::make_unique<MockBackend>(Backend::EvaluateResponseMany{
      {Backend::Effect::Allow, ""}, {{.effect = Backend::Effect::Deny}}});
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>();
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  // first lookup requests the backend and saves result in cache
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               false}})));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:read",
                                          .resource = "db:collection"}}}));

  // second lookup finds the item in the cache
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               false}})));
  EXPECT_EQ(backendPtr->calls, 1);  // no additional call
}

TEST(RbacCacheTest, queries_backend_only_for_items_not_found_in_cache) {
  auto backend = std::make_unique<MockBackend>(Backend::EvaluateResponseMany{
      {Backend::Effect::Allow, ""},
      {{.effect = Backend::Effect::Deny}, {.effect = Backend::Effect::Allow}}});
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false}}});
  auto clock = FixedClock{HashMap::Clock::now()};
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:write",
                                             .resource = "db:database"},
                                 RequestItem{.action = "db:read",
                                             .resource = "db:collection"},
                                 RequestItem{.action = "db:read",
                                             .resource = "db:collection2"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:write", .resource = "db:database"},
               false},
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               false},
              {RequestItem{.action = "db:read", .resource = "db:collection2"},
               true},
          })));
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{.items = {RequestItem{.action = "db:write",
                                          .resource = "db:database"},
                              RequestItem{.action = "db:read",
                                          .resource = "db:collection2"}}}));
}

TEST(RbacCacheTest, queries_backend_if_cache_item_is_expired) {
  auto clock = FixedClock(HashMap::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{true, origin}}});
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  // not yet expired
  clock.set(origin + CacheImpl::kItemLifetime - 1s);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 0);

  // just expired
  clock.set(origin + CacheImpl::kItemLifetime);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);

  // long expired
  clock.set(origin + CacheImpl::kItemLifetime + 20s);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 2);
}

TEST(RbacCacheTest, refreshes_used_items_that_are_almost_expired) {}

TEST(RbacCacheTest, does_not_refresh_not_recently_used_items) {}
TEST(RbacCacheTest, does_not_refresh_newly_created_items) {}
TEST(RbacCacheTest, deletes_expired_items) {}

// parallel
// parallel queries only request backend once
}  // namespace arangodb::rbac
