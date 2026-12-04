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

  auto setNextResponse(ResultT<EvaluateResponseMany> nextResponse) -> void {
    _nextResponse = nextResponse;
  }
  size_t calls = 0;
  JwtToken lastToken;
  RequestItems lastRequest;

 private:
  ResultT<EvaluateResponseMany> _nextResponse;
};

struct SimpleHashMap : HashMap {
  struct Entry {
    Entry(bool v, clock::TimePoint now = clock::Clock::now())
        : value{v}, created{now}, lastUsed{now} {}
    Entry(bool v, clock::TimePoint created, clock::TimePoint lastUsed)
        : value{v}, created{created}, lastUsed{lastUsed} {}
    bool value;
    clock::TimePoint created;
    clock::TimePoint lastUsed;
  };
  SimpleHashMap(clock::IClock& clock) : _clock{clock} {}
  SimpleHashMap(std::unordered_map<Key, Entry> map, clock::IClock& clock)
      : _map{std::move(map)}, _clock{clock} {}
  auto get(Key& key) -> std::optional<ValueSnapshot> override {
    auto iter = _map.find(key);
    if (iter == _map.end()) {
      return std::nullopt;
    }
    auto& entry = iter->second;
    entry.lastUsed = _clock.now();
    return ValueSnapshot{entry.value, entry.created};
  }
  auto put(Key& key, bool value) -> void override {
    _map.insert_or_assign(key, Entry{value, _clock.now()});
  }
  auto erase(Key& key) -> void override { _map.erase(key); };
  auto lastUsed(Key& key) -> std::optional<clock::TimePoint> override {
    auto iter = _map.find(key);
    if (iter == _map.end()) {
      return std::nullopt;
    }
    auto entry = iter->second;
    return entry.lastUsed;
  }
  auto allTimings() -> std::unordered_map<Key, Timings> override {
    auto timings = std::unordered_map<Key, Timings>{};
    for (auto const& [key, entry] : _map) {
      timings.emplace(
          key, Timings{.created = entry.created, .lastUsed = entry.lastUsed});
    }
    return timings;
  };
  auto deleteItemsAliveFor(clock::Duration lifetime) -> size_t override {
    return std::erase_if(_map, [&](const auto& item) {
      auto const& [key, entry] = item;
      return entry.created + lifetime <= _clock.now();
    });
  }
  auto size() -> size_t override { return _map.size(); }
  std::unordered_map<Key, Entry> _map;
  clock::IClock& _clock;
};

struct FixedClock : clock::IClock {
  FixedClock(clock::TimePoint now) : _now{now} {}
  auto now() const -> clock::TimePoint override { return _now; }
  auto set(clock::TimePoint now) -> void { _now = now; }

  clock::TimePoint _now;
};

auto usedEntry(clock::TimePoint creationTime) -> SimpleHashMap::Entry {
  return SimpleHashMap::Entry{
      false, creationTime, creationTime + CacheImpl::kItemRefreshWhenUsedAfter};
}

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

TEST(RbacCacheTest, lookup_returns_existing_allowed_cache_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{true}}},
      clock);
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
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false}}},
      clock);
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
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false}}},
      clock);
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
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(clock);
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
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(clock);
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
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({}));
  auto hashMap = std::make_unique<SimpleHashMap>(clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
}

TEST(RbacCacheTest, caches_backend_response_for_next_lookup) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(clock);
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
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({false, true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false}}},
      clock);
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

// expiry

TEST(RbacCacheTest, queries_backend_if_cache_item_is_expired) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{true, origin}}},
      clock);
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

// refresh

TEST(RbacCacheTest, refreshes_item_after_its_refresh_threshold) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  // just refreshable
  auto refreshTime = origin + CacheImpl::kItemEarliestRefresh;
  clock.set(refreshTime);
  EXPECT_EQ(cache.refresh(), 1);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
  // should not ask backend after old lifetime because it is not yet expired
  // (because of the refresh)
  clock.set(origin + CacheImpl::kItemLifetime);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);  // is not queried now

  // refresh does not do anything because item not old enough
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is not queried
}

TEST(RbacCacheTest, does_not_refresh_item_before_its_refresh_threshold) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  // not refreshable directly at creation time
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // not refreshable just before refreshable threshold
  clock.set(origin + CacheImpl::kItemEarliestRefresh - 1s);
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // queries backend after original lifetime
  clock.set(origin + CacheImpl::kItemLifetime);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);  // is queried now
}

TEST(RbacCacheTest, refreshes_all_refreshable_items_before_they_expire) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true, false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "A", "db:collection"}, usedEntry(origin - 5s)},
          {Key{"token", "B", "db:collection"},
           usedEntry(origin + 5s)},  // youngest
          {Key{"token", "C", "db:collection"}, usedEntry(origin)},
      },
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  // set time such that A and C are refreshable
  clock.set(origin + CacheImpl::kItemEarliestRefresh);
  EXPECT_EQ(cache.refresh(), 2);    // items A and C are refreshed
  EXPECT_EQ(backendPtr->calls, 1);  // backend is queried
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  EXPECT_EQ(
      backendPtr->lastRequest,
      (RequestItems{
          .items = {RequestItem{.action = "A", .resource = "db:collection"},
                    RequestItem{.action = "C", .resource = "db:collection"}}}));

  // advance clock to expire original lifetime of A and C
  clock.set(origin + CacheImpl::kItemLifetime);
  // A was refreshed: backend is not queried after its original lifetime
  // expired
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "A", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);
  // C was refreshed: backend is not queried after its original lifetime
  // expired
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "C", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);

  // advance clock to expire original lifetime of B
  clock.set(origin + CacheImpl::kItemLifetime + 10s);
  // B was not refreshed: backend is queried after its original lifetime
  // expired
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "B", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 2);  // is queried
}

TEST(RbacCacheTest, does_not_refresh_not_recently_used_item) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false, origin,
                                origin}}},  // last used when created
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  auto refreshTime = origin + CacheImpl::kItemEarliestRefresh;
  // just refreshable
  clock.set(refreshTime);
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // set time just before threshold for last used and do lookup: update last
  // used time
  clock.set(origin + CacheImpl::kItemRefreshWhenUsedAfter - 1s);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // try again to refresh, still not working
  clock.set(refreshTime);
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried
}

TEST(RbacCacheTest, refreshes_recently_used_item) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{false, origin,
                                origin}}},  // last used when created
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);

  // set time to threshold for last used
  clock.set(origin + CacheImpl::kItemRefreshWhenUsedAfter);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  // set time to refreshable time for item
  auto refreshTime = origin + CacheImpl::kItemEarliestRefresh;
  clock.set(refreshTime);
  EXPECT_EQ(cache.refresh(), 1);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
}

TEST(RbacCacheTest,
     refresh_ignores_backend_responses_with_not_correct_amount_of_items) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  clock.set(origin + CacheImpl::kItemEarliestRefresh);

  backendPtr->setNextResponse(respondWith({true, true}));  // too many items
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried

  backendPtr->setNextResponse(respondWith({}));  // too few items
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 2);  // is queried
}

TEST(RbacCacheTest, refresh_ignores_faulty_backend_responses) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  clock.set(origin + CacheImpl::kItemEarliestRefresh);

  backendPtr->setNextResponse(Result{TRI_ERROR_INTERNAL});
  EXPECT_EQ(cache.refresh(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
}

TEST(RbacCacheTest, deletes_expired_item) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           SimpleHashMap::Entry{true, origin}}},
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(cache.size(), 1);

  // does not delete before lifetime ends
  clock.set(origin + CacheImpl::kItemLifetime - 1s);
  EXPECT_EQ(cache.gc(), 0);
  EXPECT_EQ(cache.size(), 1);

  // deletes at lifetime end
  clock.set(origin + CacheImpl::kItemLifetime);
  EXPECT_EQ(cache.gc(), 1);
  EXPECT_EQ(cache.size(), 0);
}

TEST(RbacCacheTest, deletes_all_expired_items) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<SimpleHashMap>(
      std::unordered_map<Key, SimpleHashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           SimpleHashMap::Entry{true, origin - 5s}},
          {Key{"token", "B", "db:collection"},
           SimpleHashMap::Entry{true, origin + 5s}},  // youngest
          {Key{"token", "C", "db:collection"},
           SimpleHashMap::Entry{true, origin}},
      },
      clock);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap), clock);
  EXPECT_EQ(cache.size(), 3);

  // set time such that A and C are expired
  clock.set(origin + CacheImpl::kItemLifetime);
  EXPECT_EQ(cache.gc(), 2);
  EXPECT_EQ(cache.size(), 1);
}

// parallel
// parallel queries only request backend once
}  // namespace arangodb::rbac
