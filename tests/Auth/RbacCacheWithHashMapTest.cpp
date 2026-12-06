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
#include "Auth/Rbac/NoHashMap.h"
#include "Auth/Rbac/RequestItem.h"
#include "Auth/Rbac/ShardedHashMap.h"
#include "Auth/Rbac/SimpleHashMap.h"

#include <gtest/gtest.h>

#include <concepts>
#include <string>
#include <unordered_set>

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

/**
 * Converts an async to a future, such that a test can wait for its result
 */
template<typename T>
auto asFuture(async<T> awaited) -> futures::Future<T> {
  co_return co_await std::move(awaited);
}

struct FixedClock : clock::IClock {
  FixedClock(clock::TimePoint now) : _now{now} {}
  auto now() const -> clock::TimePoint override { return _now; }
  auto set(clock::TimePoint now) -> void { _now = now; }

  clock::TimePoint _now;
};

/**
 * Timings used by the hash maps in these tests
 */
auto const timings = HashMap::Timings::fromLifetime(60s);

/**
 * Maximal number of items of the hash maps in these tests
 */
auto const maxItems = size_t{100000};

auto entry(bool value) -> HashMap::Entry {
  return HashMap::Entry{value, clock::Clock::now(), clock::Clock::now()};
}
auto entry(clock::TimePoint creationTime) -> HashMap::Entry {
  return HashMap::Entry{true, creationTime, creationTime};
}
auto usedEntry(clock::TimePoint creationTime) -> HashMap::Entry {
  return HashMap::Entry{false, creationTime,
                        creationTime + timings.itemRefreshWhenUsedAfter};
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

/**
 * Runs each test against a cache with every hash map implementation
 */
template<typename HashMapType>
struct RbacCacheWithHashMapTest : ::testing::Test {};

/**
 * Names the hash map implementation in the test name
 *
 * Tests are called e.g.
 * RbacCacheWithHashMapTest/Simple.caches_backend_response_for_next_lookup
 */
struct CacheHashMapNames {
  template<typename HashMapType>
  static auto GetName(int) -> std::string {
    if constexpr (std::same_as<HashMapType, SimpleHashMap>) {
      return "Simple";
    } else {
      return "Sharded";
    }
  }
};

using CacheHashMapTypes = ::testing::Types<SimpleHashMap, ShardedHashMap<64>>;
TYPED_TEST_SUITE(RbacCacheWithHashMapTest, CacheHashMapTypes,
                 CacheHashMapNames);

// lookup

TYPED_TEST(RbacCacheWithHashMapTest,
           lookup_returns_existing_allowed_cache_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, entry(true)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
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

TYPED_TEST(RbacCacheWithHashMapTest,
           lookup_returns_existing_denied_cache_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, entry(false)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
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

TYPED_TEST(RbacCacheWithHashMapTest, key_components_are_distinctly_cached) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, entry(false)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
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

TYPED_TEST(RbacCacheWithHashMapTest,
           queries_backend_for_non_existing_allowed_cache_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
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

TYPED_TEST(RbacCacheWithHashMapTest,
           queries_backend_for_non_existing_denied_cache_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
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

TYPED_TEST(RbacCacheWithHashMapTest,
           errors_when_item_non_existent_in_cache_nor_in_backend) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({}));
  auto hashMap = std::make_unique<TypeParam>(clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_FALSE(cache
                   .lookup(JwtToken{"token"},
                           RequestItems{.items = {RequestItem{
                                            .action = "db:read",
                                            .resource = "db:collection"}}})
                   .ok());
}

TYPED_TEST(RbacCacheWithHashMapTest, caches_backend_response_for_next_lookup) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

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

TYPED_TEST(RbacCacheWithHashMapTest,
           queries_backend_only_for_items_not_found_in_cache) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({false, true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, entry(false)}},
      clock, timings, maxItems);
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

TYPED_TEST(RbacCacheWithHashMapTest, queries_backend_if_cache_item_is_expired) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, entry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // not yet expired
  clock.set(origin + timings.itemLifetime - 1s);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 0);

  // just expired
  clock.set(origin + timings.itemLifetime);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);

  // long expired
  clock.set(origin + timings.itemLifetime + 20s);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 2);
}

// refresh

TYPED_TEST(RbacCacheWithHashMapTest,
           refreshes_item_after_its_refresh_threshold) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // just refreshable
  auto refreshTime = origin + timings.itemEarliestRefresh;
  clock.set(refreshTime);
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 1);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
  // should not ask backend after old lifetime because it is not yet expired
  // (because of the refresh)
  clock.set(origin + timings.itemLifetime);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);  // is not queried now

  // refresh does not do anything because item not old enough
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is not queried
}

TYPED_TEST(RbacCacheWithHashMapTest,
           does_not_refresh_item_before_its_refresh_threshold) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // not refreshable directly at creation time
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // not refreshable just before refreshable threshold
  clock.set(origin + timings.itemEarliestRefresh - 1s);
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // queries backend after original lifetime
  clock.set(origin + timings.itemLifetime);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);  // is queried now
}

TYPED_TEST(RbacCacheWithHashMapTest,
           refreshes_all_refreshable_items_before_they_expire) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true, false}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"}, usedEntry(origin - 5s)},
          {Key{"token", "B", "db:collection"},
           usedEntry(origin + 5s)},  // youngest
          {Key{"token", "C", "db:collection"}, usedEntry(origin)},
      },
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // set time such that A and C are refreshable
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(),
            2);                     // items A and C are refreshed
  EXPECT_EQ(backendPtr->calls, 1);  // backend is queried
  EXPECT_EQ(backendPtr->lastToken, JwtToken{"token"});
  // order of items depends on the hash map
  EXPECT_EQ(
      std::unordered_set<RequestItem>(backendPtr->lastRequest.items.begin(),
                                      backendPtr->lastRequest.items.end()),
      (std::unordered_set<RequestItem>{
          RequestItem{.action = "A", .resource = "db:collection"},
          RequestItem{.action = "C", .resource = "db:collection"}}));

  // advance clock to expire original lifetime of A and C
  clock.set(origin + timings.itemLifetime);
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
  clock.set(origin + timings.itemLifetime + 10s);
  // B was not refreshed: backend is queried after its original lifetime
  // expired
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "B", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 2);  // is queried
}

TYPED_TEST(RbacCacheWithHashMapTest, does_not_refresh_not_recently_used_item) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           HashMap::Entry{false, origin, origin}}},  // last used when created
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  auto refreshTime = origin + timings.itemEarliestRefresh;
  // just refreshable
  clock.set(refreshTime);
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // set time just before threshold for last used and do lookup: update last
  // used time
  clock.set(origin + timings.itemRefreshWhenUsedAfter - 1s);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried

  // try again to refresh, still not working
  clock.set(refreshTime);
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 0);  // is not queried
}

TYPED_TEST(RbacCacheWithHashMapTest, refreshes_recently_used_item) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           HashMap::Entry{false, origin, origin}}},  // last used when created
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // set time to threshold for last used
  clock.set(origin + timings.itemRefreshWhenUsedAfter);
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});
  // set time to refreshable time for item
  auto refreshTime = origin + timings.itemEarliestRefresh;
  clock.set(refreshTime);
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 1);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
}

TYPED_TEST(RbacCacheWithHashMapTest,
           refresh_ignores_backend_responses_with_not_correct_amount_of_items) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  clock.set(origin + timings.itemEarliestRefresh);

  backendPtr->setNextResponse(respondWith({true, true}));  // too many items
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried

  backendPtr->setNextResponse(respondWith({}));  // too few items
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 2);  // is queried
}

TYPED_TEST(RbacCacheWithHashMapTest, refresh_ignores_faulty_backend_responses) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  clock.set(origin + timings.itemEarliestRefresh);

  backendPtr->setNextResponse(Result{TRI_ERROR_INTERNAL});
  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // is queried
}

TYPED_TEST(RbacCacheWithHashMapTest, deletes_expired_item) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, entry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_EQ(cache.size(), 1);

  // does not delete before lifetime ends
  clock.set(origin + timings.itemLifetime - 1s);
  EXPECT_EQ(cache.gc(), 0);
  EXPECT_EQ(cache.size(), 1);

  // deletes at lifetime end
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(cache.gc(), 1);
  EXPECT_EQ(cache.size(), 0);
}

TYPED_TEST(RbacCacheWithHashMapTest, deletes_all_expired_items) {
  auto clock = FixedClock(clock::Clock::now());
  auto origin = clock.now();
  auto backend = std::make_unique<MockBackend>();
  auto hashMap = std::make_unique<TypeParam>(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"}, entry(origin - 5s)},
          {Key{"token", "B", "db:collection"}, entry(origin + 5s)},  // youngest
          {Key{"token", "C", "db:collection"}, entry(origin)}},
      clock, timings, maxItems);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));
  EXPECT_EQ(cache.size(), 3);

  // set time such that A and C are expired
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(cache.gc(), 2);
  EXPECT_EQ(cache.size(), 1);
}

// full cache

TYPED_TEST(RbacCacheWithHashMapTest,
           queries_backend_for_items_that_did_not_fit) {
  auto clock = FixedClock{clock::Clock::now()};
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto hashMap = std::make_unique<TypeParam>(clock, timings, 1);
  auto cache = CacheImpl(std::move(backend), std::move(hashMap));

  // first item fills the cache
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "A", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 1);
  EXPECT_EQ(cache.size(), 1);

  // second item is answered correctly but not cached
  EXPECT_EQ(cache.lookup(
                JwtToken{"token"},
                RequestItems{.items = {RequestItem{
                                 .action = "B", .resource = "db:collection"}}}),
            (ResultT<std::unordered_map<RequestItem, bool>>::success(
                std::unordered_map<RequestItem, bool>{
                    {RequestItem{.action = "B", .resource = "db:collection"},
                     true}})));
  EXPECT_EQ(backendPtr->calls, 2);
  EXPECT_EQ(cache.size(), 1);
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "B", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 3);  // is queried again

  // first item is still cached
  cache.lookup(JwtToken{"token"},
               RequestItems{.items = {RequestItem{
                                .action = "A", .resource = "db:collection"}}});
  EXPECT_EQ(backendPtr->calls, 3);  // no additional call
}

// switched off cache

TEST(RbacCacheWithNoHashMapTest, queries_backend_for_every_lookup) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto cache = CacheImpl(std::move(backend), std::make_unique<NoHashMap>());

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

  // same lookup queries the backend again and gets its current response
  backendPtr->setNextResponse(respondWith({false}));
  EXPECT_EQ(
      cache.lookup(
          JwtToken{"token"},
          RequestItems{.items = {RequestItem{.action = "db:read",
                                             .resource = "db:collection"}}}),
      (ResultT<std::unordered_map<RequestItem, bool>>::success(
          std::unordered_map<RequestItem, bool>{
              {RequestItem{.action = "db:read", .resource = "db:collection"},
               false}})));
  EXPECT_EQ(backendPtr->calls, 2);
  EXPECT_EQ(cache.size(), 0);
}

TEST(RbacCacheWithNoHashMapTest, has_nothing_to_refresh_or_delete) {
  auto backend = std::make_unique<MockBackend>(respondWith({true}));
  auto backendPtr = backend.get();
  auto cache = CacheImpl(std::move(backend), std::make_unique<NoHashMap>());
  cache.lookup(
      JwtToken{"token"},
      RequestItems{.items = {RequestItem{.action = "db:read",
                                         .resource = "db:collection"}}});

  EXPECT_EQ(asFuture(cache.refresh()).waitAndGet(), 0);
  EXPECT_EQ(cache.gc(), 0);
  EXPECT_EQ(backendPtr->calls, 1);  // only the lookup
}

// parallel
// parallel queries only request backend once
}  // namespace arangodb::rbac
