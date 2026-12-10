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

#include "Auth/Rbac/NoHashMap.h"
#include "Auth/Rbac/ShardedHashMap.h"
#include "Auth/Rbac/SimpleHashMap.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <concepts>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace arangodb::rbac {

namespace {

/**
 * Clock that only advances when the test sets a new time
 */
struct FixedClock : clock::IClock {
  explicit FixedClock(clock::TimePoint now) : _now{now} {}
  auto now() const -> clock::TimePoint override { return _now; }
  auto set(clock::TimePoint now) -> void { _now = now; }

 private:
  clock::TimePoint _now;
};

/**
 * Clock that several threads can advance concurrently
 */
struct AdvancingClock : clock::IClock {
  explicit AdvancingClock(clock::TimePoint origin) : _origin{origin} {}
  auto now() const -> clock::TimePoint override {
    return _origin + clock::Duration{_elapsed.load()};
  }
  auto advance(clock::Duration step) -> void {
    _elapsed.fetch_add(step.count());
  }

 private:
  clock::TimePoint const _origin;
  std::atomic<clock::Duration::rep> _elapsed = 0;
};

/**
 * Timings used by the hash maps in these tests
 */
auto const timings = HashMap::Timings::fromLifetime(60s);

/**
 * Maximal number of items of the hash maps in these tests
 */
auto const maxItems = size_t{100000};

/**
 * Creates an entry that was used late enough in its lifetime to be refreshed
 */
auto usedEntry(clock::TimePoint creationTime) -> HashMap::Entry {
  return HashMap::Entry{
      .value = true,
      .created = creationTime,
      .lastUsed = creationTime + timings.itemRefreshWhenUsedAfter};
}

/**
 * Converts keys to a set, to compare them independent of their order
 */
auto asSet(std::vector<Key> const& keys) -> std::unordered_set<Key> {
  return std::unordered_set<Key>(keys.begin(), keys.end());
}

/**
 * Runs each test against every hash map implementation
 *
 * A hash map implementation needs to be constructible from a clock and from
 * initial entries together with a clock.
 */
template<typename HashMapType>
struct RbacHashMapTest : ::testing::Test {};

/**
 * Names the hash map implementation in the test name
 *
 * Tests are called e.g. RbacHashMapTest/Simple.gives_existing_item
 */
struct HashMapNames {
  template<typename HashMapType>
  static auto GetName(int) -> std::string {
    if constexpr (std::same_as<HashMapType, SimpleHashMap>) {
      return "Simple";
    } else {
      return "Sharded";
    }
  }
};

using HashMapTypes = ::testing::Types<SimpleHashMap, ShardedHashMap<64>>;
TYPED_TEST_SUITE(RbacHashMapTest, HashMapTypes, HashMapNames);

// get

TYPED_TEST(RbacHashMapTest, gives_existing_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto allowedKey = Key{"token", "db:read", "db:collection"};
  auto deniedKey = Key{"token", "db:write", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {allowedKey,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}},
          {deniedKey,
           HashMap::Entry{
               .value = false, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);
  EXPECT_EQ(hashMap.get(allowedKey), std::optional<bool>{true});
  EXPECT_EQ(hashMap.get(deniedKey), std::optional<bool>{false});
}

TYPED_TEST(RbacHashMapTest, cannot_return_non_existing_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);
  auto otherTokenKey = Key{"other_token", "db:read", "db:collection"};
  EXPECT_FALSE(hashMap.get(otherTokenKey).has_value());
  auto otherActionKey = Key{"token", "db:write", "db:collection"};
  EXPECT_FALSE(hashMap.get(otherActionKey).has_value());
  auto otherResourceKey = Key{"token", "db:read", "db:database"};
  EXPECT_FALSE(hashMap.get(otherResourceKey).has_value());
}

TYPED_TEST(RbacHashMapTest, gives_only_non_expired_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);

  // not yet expired
  clock.set(origin + timings.itemLifetime - 1s);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // just expired (using the item before did not extend its lifetime)
  clock.set(origin + timings.itemLifetime);
  EXPECT_FALSE(hashMap.get(key).has_value());

  // long expired
  clock.set(origin + timings.itemLifetime + 20s);
  EXPECT_FALSE(hashMap.get(key).has_value());
}

TYPED_TEST(RbacHashMapTest, updates_last_used_when_requesting_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key, HashMap::Entry{.value = true,
                               .created = origin,
                               .lastUsed = origin}}},  // last used when created
      clock, timings, maxItems);

  // old enough but not recently used: not refreshable
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // use item just before threshold for last used: still not refreshable
  clock.set(origin + timings.itemRefreshWhenUsedAfter - 1s);
  hashMap.get(key);
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // use item at threshold for last used
  clock.set(origin + timings.itemRefreshWhenUsedAfter);
  hashMap.get(key);

  // now it is refreshable
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{key}));
}

// put

TYPED_TEST(RbacHashMapTest, adds_new_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, maxItems);
  auto allowedKey = Key{"token", "db:read", "db:collection"};
  auto deniedKey = Key{"token", "db:write", "db:collection"};

  hashMap.put(allowedKey, true);
  hashMap.put(deniedKey, false);

  EXPECT_EQ(hashMap.size(), 2);
  EXPECT_EQ(hashMap.get(allowedKey), std::optional<bool>{true});
  EXPECT_EQ(hashMap.get(deniedKey), std::optional<bool>{false});
}

TYPED_TEST(RbacHashMapTest, updates_existing_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);

  hashMap.put(key, false);

  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{false});
}

TYPED_TEST(RbacHashMapTest, updates_creation_time_when_updating_an_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);

  clock.set(origin + 30s);
  hashMap.put(key, true);

  // still alive after original lifetime
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // expires after lifetime counted from update
  clock.set(origin + 30s + timings.itemLifetime);
  EXPECT_FALSE(hashMap.get(key).has_value());
}

TYPED_TEST(RbacHashMapTest, resets_last_used_when_updating_an_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{{key, usedEntry(origin)}}, clock,
      timings, maxItems);

  // is refreshable before update
  auto const updateTime = origin + timings.itemEarliestRefresh;
  clock.set(updateTime);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{key}));

  hashMap.put(key, true);

  // old enough after update but not used since: not refreshable
  clock.set(updateTime + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

TYPED_TEST(RbacHashMapTest,
           makes_expired_item_available_again_when_updating_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);

  // expired
  clock.set(origin + timings.itemLifetime);
  EXPECT_FALSE(hashMap.get(key).has_value());

  hashMap.put(key, false);

  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{false});
}

TYPED_TEST(RbacHashMapTest, item_is_not_refreshable_directly_after_adding_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, maxItems);
  auto key = Key{"token", "db:read", "db:collection"};

  hashMap.put(key, true);

  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

TYPED_TEST(RbacHashMapTest,
           item_is_not_refreshable_directly_after_updating_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{{key, usedEntry(origin)}}, clock,
      timings, maxItems);

  // is refreshable before update
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{key}));

  hashMap.put(key, true);

  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

// refreshable keys

TYPED_TEST(RbacHashMapTest, refreshable_keys_have_already_a_certain_lifetime) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);

  // not refreshable directly at creation time
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // not refreshable just before refreshable threshold
  clock.set(origin + timings.itemEarliestRefresh - 1s);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // just refreshable
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "db:read", "db:collection"}}));
}

TYPED_TEST(RbacHashMapTest, refreshable_keys_are_items_recently_used) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           HashMap::Entry{.value = true,
                          .created = origin,
                          .lastUsed = origin}},  // last used when created
          {Key{"token", "B", "db:collection"},
           HashMap::Entry{.value = true,
                          .created = origin,
                          .lastUsed = origin +
                                      timings.itemRefreshWhenUsedAfter -
                                      1s}},  // last used just before threshold
          {Key{"token", "C", "db:collection"},
           HashMap::Entry{
               .value = true,
               .created = origin,
               .lastUsed = origin + timings.itemRefreshWhenUsedAfter}}},
      clock, timings, maxItems);

  // all items are old enough, only C was used recently enough
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "C", "db:collection"}}));
}

TYPED_TEST(RbacHashMapTest, refreshable_keys_are_not_expired) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);

  // still refreshable just before lifetime ends
  clock.set(origin + timings.itemLifetime - 1s);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "db:read", "db:collection"}}));

  // expired: not refreshable any more, only waits for garbage collection
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
  EXPECT_EQ(hashMap.size(), 1);
}

TYPED_TEST(RbacHashMapTest, gives_all_refreshable_keys) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"}, usedEntry(origin - 5s)},
          {Key{"token", "B", "db:collection"},
           usedEntry(origin + 5s)},  // youngest
          {Key{"other_token", "C", "db:collection"}, usedEntry(origin)}},
      clock, timings, maxItems);

  // set time such that A and C are refreshable
  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(
      asSet(hashMap.allRefreshableKeys()),
      (std::unordered_set<Key>{Key{"token", "A", "db:collection"},
                               Key{"other_token", "C", "db:collection"}}));
}

// gc and size

TYPED_TEST(RbacHashMapTest, garbage_collection_keeps_non_expired_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);

  // does not delete before lifetime ends
  clock.set(origin + timings.itemLifetime - 1s);
  EXPECT_EQ(hashMap.gc(), 0);
  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // deletes at lifetime end
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(hashMap.gc(), 1);
  EXPECT_EQ(hashMap.size(), 0);
}

TYPED_TEST(RbacHashMapTest, garbage_collection_deletes_all_expired_items) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto youngestKey = Key{"token", "B", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin - 5s, .lastUsed = origin - 5s}},
          {youngestKey,
           HashMap::Entry{
               .value = true, .created = origin + 5s, .lastUsed = origin + 5s}},
          {Key{"token", "C", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);

  // set time such that A and C are expired
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(hashMap.gc(), 2);
  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(youngestKey), std::optional<bool>{true});

  // nothing left to delete
  EXPECT_EQ(hashMap.gc(), 0);
}

TYPED_TEST(RbacHashMapTest,
           size_includes_expired_items_until_garbage_collection) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}},
          {Key{"token", "B", "db:collection"},
           HashMap::Entry{
               .value = false, .created = origin, .lastUsed = origin}}},
      clock, timings, maxItems);
  EXPECT_EQ(hashMap.size(), 2);

  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(hashMap.size(), 2);
}

// maximal number of items

TYPED_TEST(RbacHashMapTest, does_not_store_new_items_when_full) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, 2);
  auto firstKey = Key{"token", "A", "db:collection"};
  auto secondKey = Key{"token", "B", "db:collection"};
  auto thirdKey = Key{"token", "C", "db:collection"};

  hashMap.put(firstKey, true);
  hashMap.put(secondKey, true);
  hashMap.put(thirdKey, true);

  EXPECT_EQ(hashMap.size(), 2);
  EXPECT_EQ(hashMap.get(firstKey), std::optional<bool>{true});
  EXPECT_EQ(hashMap.get(secondKey), std::optional<bool>{true});
  EXPECT_FALSE(hashMap.get(thirdKey).has_value());
}

TYPED_TEST(RbacHashMapTest, updates_existing_items_when_full) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, 2);
  auto firstKey = Key{"token", "A", "db:collection"};
  auto secondKey = Key{"token", "B", "db:collection"};
  hashMap.put(firstKey, true);
  hashMap.put(secondKey, true);

  hashMap.put(firstKey, false);

  EXPECT_EQ(hashMap.size(), 2);
  EXPECT_EQ(hashMap.get(firstKey), std::optional<bool>{false});
}

TYPED_TEST(RbacHashMapTest, stores_new_items_again_after_garbage_collection) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(clock, timings, 2);
  auto firstKey = Key{"token", "A", "db:collection"};
  auto secondKey = Key{"token", "B", "db:collection"};
  auto thirdKey = Key{"token", "C", "db:collection"};
  hashMap.put(firstKey, true);
  hashMap.put(secondKey, true);

  // expired items still take up space
  clock.set(origin + timings.itemLifetime);
  hashMap.put(thirdKey, true);
  EXPECT_FALSE(hashMap.get(thirdKey).has_value());

  // garbage collection makes room
  EXPECT_EQ(hashMap.gc(), 2);
  hashMap.put(thirdKey, true);
  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(thirdKey), std::optional<bool>{true});
}

// configured timings

TYPED_TEST(RbacHashMapTest, items_expire_after_configured_lifetime) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock,
      HashMap::Timings{.itemLifetime = 10s,
                       .itemEarliestRefresh = 8s,
                       .itemRefreshWhenUsedAfter = 5s},
      maxItems);

  // not yet expired
  clock.set(origin + 10s - 1s);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});
  EXPECT_EQ(hashMap.gc(), 0);

  // just expired
  clock.set(origin + 10s);
  EXPECT_FALSE(hashMap.get(key).has_value());
  EXPECT_EQ(hashMap.gc(), 1);
}

TYPED_TEST(RbacHashMapTest, new_items_expire_after_configured_lifetime) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = TypeParam(clock,
                           HashMap::Timings{.itemLifetime = 10s,
                                            .itemEarliestRefresh = 8s,
                                            .itemRefreshWhenUsedAfter = 5s},
                           maxItems);
  hashMap.put(key, true);

  // not yet expired
  clock.set(origin + 10s - 1s);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // just expired
  clock.set(origin + 10s);
  EXPECT_FALSE(hashMap.get(key).has_value());
}

TYPED_TEST(RbacHashMapTest, refreshable_keys_follow_configured_thresholds) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = TypeParam(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           HashMap::Entry{.value = true,
                          .created = origin,
                          .lastUsed = origin + 10s -
                                      1s}},  // last used just before threshold
          {Key{"token", "B", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin + 10s}}},
      clock,
      HashMap::Timings{.itemLifetime = 100s,
                       .itemEarliestRefresh = 20s,
                       .itemRefreshWhenUsedAfter = 10s},
      maxItems);

  // not refreshable just before configured refreshable threshold
  clock.set(origin + 20s - 1s);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // old enough, only B was used recently enough
  clock.set(origin + 20s);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "B", "db:collection"}}));

  // expired after configured lifetime
  clock.set(origin + 100s);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

// concurrency

// Mainly a target for the thread sanitizer: threads advance the clock while
// they work, so items expire, become refreshable and get garbage collected
// during the run.
TYPED_TEST(RbacHashMapTest, stays_consistent_when_used_by_several_threads) {
  auto clock = AdvancingClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, maxItems);
  // each key is always put with the same value
  auto const items = std::vector<std::pair<Key, bool>>{
      {Key{"token", "A", "db:collection"}, true},
      {Key{"token", "B", "db:collection"}, false},
      {Key{"token", "C", "db:collection"}, true},
      {Key{"token", "D", "db:collection"}, false},
      {Key{"other_token", "A", "db:collection"}, false},
      {Key{"other_token", "B", "db:collection"}, true},
      {Key{"other_token", "C", "db:collection"}, false},
      {Key{"other_token", "D", "db:collection"}, true}};

  {
    auto threads = std::vector<std::jthread>{};
    for (auto threadIndex = size_t{0}; threadIndex < 8; threadIndex++) {
      threads.emplace_back([&, threadIndex] {
        for (auto iteration = size_t{0}; iteration < 20000; iteration++) {
          clock.advance(100ms);
          auto [key, value] =
              items[(threadIndex + iteration / 64 + iteration) % items.size()];
          if (iteration % 64 == 0) {
            hashMap.put(key, value);
          } else if (iteration % 16 == 1) {
            EXPECT_LE(hashMap.gc(), items.size());
          } else if (iteration % 16 == 2) {
            for (auto const& refreshableKey : hashMap.allRefreshableKeys()) {
              EXPECT_NE(std::ranges::find(items, refreshableKey,
                                          &std::pair<Key, bool>::first),
                        items.end());
            }
          } else if (iteration % 16 == 3) {
            EXPECT_LE(hashMap.size(), items.size());
          } else {
            auto const cached = hashMap.get(key);
            if (cached.has_value()) {
              EXPECT_EQ(cached.value(), value);
            }
          }
        }
      });
    }
  }  // joins all threads

  // hash map still works as expected
  for (auto [key, value] : items) {
    hashMap.put(key, value);
    EXPECT_EQ(hashMap.get(key), std::optional<bool>{value});
  }
  EXPECT_EQ(hashMap.size(), items.size());
}

// key view

TEST(RbacKeyViewTest, has_same_hash_as_its_key) {
  auto const key = Key{"token", "db:read", "db:collection"};
  EXPECT_EQ(KeyView{key}.hash, std::hash<Key>{}(key));
  EXPECT_EQ((KeyView{"token", "db:read", "db:collection"}).hash,
            std::hash<Key>{}(key));
  EXPECT_EQ(std::hash<Key>{}(KeyView{key}), std::hash<Key>{}(key));
}

TEST(RbacKeyViewTest, equals_key_with_same_components) {
  auto const key = Key{"token", "db:read", "db:collection"};
  EXPECT_TRUE(std::equal_to<Key>{}(KeyView{key}, key));
  EXPECT_TRUE(std::equal_to<Key>{}(key, KeyView{key}));
  EXPECT_TRUE(std::equal_to<Key>{}(
      (KeyView{"token", "db:read", "db:collection"}), key));
}

TEST(RbacKeyViewTest, differs_from_key_with_another_component) {
  auto const key = Key{"token", "db:read", "db:collection"};
  EXPECT_FALSE(std::equal_to<Key>{}(
      (KeyView{"other_token", "db:read", "db:collection"}), key));
  EXPECT_FALSE(std::equal_to<Key>{}(
      (KeyView{"token", "db:write", "db:collection"}), key));
  EXPECT_FALSE(
      std::equal_to<Key>{}((KeyView{"token", "db:read", "db:database"}), key));
  EXPECT_FALSE(
      std::equal_to<Key>{}(key, (KeyView{"token", "db:read", "db:database"})));
}

TEST(RbacKeyViewTest, does_not_mix_up_neighbouring_components) {
  // same characters overall, but split differently into components
  auto const key = Key{"token", "ab", "c"};
  EXPECT_FALSE(std::equal_to<Key>{}((KeyView{"token", "a", "bc"}), key));
}

TEST(RbacKeyViewTest, finds_item_in_map_of_keys) {
  auto const items = std::unordered_map<Key, bool>{
      {Key{"token", "db:read", "db:collection"}, true}};
  EXPECT_NE(items.find(KeyView{"token", "db:read", "db:collection"}),
            items.end());
  EXPECT_EQ(items.find(KeyView{"token", "db:write", "db:collection"}),
            items.end());
}

TEST(RbacKeyViewTest, keys_differ_if_any_component_differs) {
  auto const key = Key{"token", "db:read", "db:collection"};
  EXPECT_EQ(key, (Key{"token", "db:read", "db:collection"}));
  EXPECT_NE(key, (Key{"other_token", "db:read", "db:collection"}));
  EXPECT_NE(key, (Key{"token", "db:write", "db:collection"}));
  EXPECT_NE(key, (Key{"token", "db:read", "db:database"}));
}

TEST(RbacKeyViewTest, creates_key_that_owns_its_strings) {
  EXPECT_EQ((KeyView{"token", "db:read", "db:collection"}).toKey(),
            (Key{"token", "db:read", "db:collection"}));
}

// no hash map

TEST(RbacNoHashMapTest, never_gives_an_item) {
  auto hashMap = NoHashMap{};
  auto const key = Key{"token", "db:read", "db:collection"};
  EXPECT_FALSE(hashMap.get(key).has_value());

  hashMap.put(key, true);

  EXPECT_FALSE(hashMap.get(key).has_value());
}

TEST(RbacNoHashMapTest, stays_empty) {
  auto hashMap = NoHashMap{};
  auto const key = Key{"token", "db:read", "db:collection"};

  hashMap.put(key, true);
  hashMap.get(key);

  EXPECT_EQ(hashMap.size(), 0);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
  EXPECT_EQ(hashMap.gc(), 0);
}

// timings

TEST(RbacHashMapTimingsTest, derives_refresh_thresholds_from_lifetime) {
  auto const derived = HashMap::Timings::fromLifetime(120s);
  EXPECT_EQ(derived.itemLifetime, clock::Duration{120s});
  EXPECT_EQ(derived.itemEarliestRefresh, clock::Duration{100s});
  EXPECT_EQ(derived.itemRefreshWhenUsedAfter, clock::Duration{60s});
}

TEST(RbacHashMapTimingsTest,
     maintenance_runs_twice_while_an_item_is_refreshable) {
  EXPECT_EQ((HashMap::Timings{.itemLifetime = 100s,
                              .itemEarliestRefresh = 60s,
                              .itemRefreshWhenUsedAfter = 50s})
                .maintenanceInterval(),
            clock::Duration{20s});
  EXPECT_EQ(HashMap::Timings::fromLifetime(120s).maintenanceInterval(),
            clock::Duration{10s});
}

TEST(RbacHashMapTimingsTest, maintenance_runs_at_most_every_100ms) {
  EXPECT_EQ((HashMap::Timings{.itemLifetime = 100ms,
                              .itemEarliestRefresh = 60ms,
                              .itemRefreshWhenUsedAfter = 50ms})
                .maintenanceInterval(),
            clock::Duration{100ms});
}

// sharded hash map
//
// These tests use many more items than shards, such that every shard holds
// several items, and run with different numbers of shards.

/**
 * Gives a distinct key per index, spread over ten tokens
 */
auto keyFor(size_t index) -> Key {
  return Key{"token" + std::to_string(index % 10),
             "action" + std::to_string(index), "db:collection"};
}

/**
 * Gives the value that the item with the given index always has
 */
auto valueFor(size_t index) -> bool { return index % 2 == 0; }

/**
 * Runs each test against sharded hash maps with different numbers of shards
 */
template<typename HashMapType>
struct RbacShardedHashMapTest : ::testing::Test {};

/**
 * Names the number of shards in the test name
 *
 * Tests are called e.g. RbacShardedHashMapTest/16Shards.keeps_many_items
 */
struct ShardCountNames {
  template<typename HashMapType>
  static auto GetName(int) -> std::string {
    if constexpr (std::same_as<HashMapType, ShardedHashMap<1>>) {
      return "1Shard";
    } else if constexpr (std::same_as<HashMapType, ShardedHashMap<2>>) {
      return "2Shards";
    } else if constexpr (std::same_as<HashMapType, ShardedHashMap<16>>) {
      return "16Shards";
    } else {
      return "64Shards";
    }
  }
};

using ShardedHashMapTypes =
    ::testing::Types<ShardedHashMap<1>, ShardedHashMap<2>, ShardedHashMap<16>,
                     ShardedHashMap<64>>;
TYPED_TEST_SUITE(RbacShardedHashMapTest, ShardedHashMapTypes, ShardCountNames);

TYPED_TEST(RbacShardedHashMapTest, keeps_many_items) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, maxItems);

  for (auto index = size_t{0}; index < 1000; index++) {
    hashMap.put(keyFor(index), valueFor(index));
  }

  EXPECT_EQ(hashMap.size(), 1000);
  for (auto index = size_t{0}; index < 1000; index++) {
    EXPECT_EQ(hashMap.get(keyFor(index)), std::optional<bool>{valueFor(index)});
  }
}

TYPED_TEST(RbacShardedHashMapTest, finds_many_items_it_was_created_with) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto entries = std::unordered_map<Key, HashMap::Entry>{};
  for (auto index = size_t{0}; index < 1000; index++) {
    entries.emplace(keyFor(index), HashMap::Entry{.value = valueFor(index),
                                                  .created = origin,
                                                  .lastUsed = origin});
  }
  auto hashMap = TypeParam(entries, clock, timings, maxItems);

  EXPECT_EQ(hashMap.size(), 1000);
  for (auto index = size_t{0}; index < 1000; index++) {
    EXPECT_EQ(hashMap.get(keyFor(index)), std::optional<bool>{valueFor(index)});
  }
}

TYPED_TEST(RbacShardedHashMapTest, gives_refreshable_keys_of_all_shards) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto entries = std::unordered_map<Key, HashMap::Entry>{};
  auto refreshableKeys = std::unordered_set<Key>{};
  for (auto index = size_t{0}; index < 1000; index++) {
    // every second item was used late enough to be refreshed
    entries.emplace(keyFor(index), index % 2 == 0
                                       ? usedEntry(origin)
                                       : HashMap::Entry{.value = true,
                                                        .created = origin,
                                                        .lastUsed = origin});
    if (index % 2 == 0) {
      refreshableKeys.emplace(keyFor(index));
    }
  }
  auto hashMap = TypeParam(entries, clock, timings, maxItems);

  clock.set(origin + timings.itemEarliestRefresh);
  EXPECT_EQ(asSet(hashMap.allRefreshableKeys()), refreshableKeys);
}

TYPED_TEST(RbacShardedHashMapTest, garbage_collects_all_shards) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto entries = std::unordered_map<Key, HashMap::Entry>{};
  for (auto index = size_t{0}; index < 1000; index++) {
    // every second item is 5s younger than the others
    auto const created = index % 2 == 0 ? origin : origin + 5s;
    entries.emplace(keyFor(index), HashMap::Entry{.value = valueFor(index),
                                                  .created = created,
                                                  .lastUsed = created});
  }
  auto hashMap = TypeParam(entries, clock, timings, maxItems);

  // set time such that the older half of the items is expired
  clock.set(origin + timings.itemLifetime);
  EXPECT_EQ(hashMap.gc(), 500);
  EXPECT_EQ(hashMap.size(), 500);
  for (auto index = size_t{0}; index < 1000; index++) {
    if (index % 2 == 0) {
      EXPECT_FALSE(hashMap.get(keyFor(index)).has_value());
    } else {
      EXPECT_EQ(hashMap.get(keyFor(index)),
                std::optional<bool>{valueFor(index)});
    }
  }
}

// Mainly a target for the thread sanitizer: all threads add the same new
// items at the same time, so they race for the exclusive lock of a shard and
// only one of them can insert an item.
TYPED_TEST(RbacShardedHashMapTest,
           adds_each_item_once_when_several_threads_put_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, maxItems);

  {
    auto threads = std::vector<std::jthread>{};
    for (auto threadIndex = size_t{0}; threadIndex < 8; threadIndex++) {
      threads.emplace_back([&] {
        for (auto index = size_t{0}; index < 1000; index++) {
          hashMap.put(keyFor(index), valueFor(index));
          EXPECT_EQ(hashMap.get(keyFor(index)),
                    std::optional<bool>{valueFor(index)});
        }
      });
    }
  }  // joins all threads

  EXPECT_EQ(hashMap.size(), 1000);
  for (auto index = size_t{0}; index < 1000; index++) {
    EXPECT_EQ(hashMap.get(keyFor(index)), std::optional<bool>{valueFor(index)});
  }
}

// Mainly a target for the thread sanitizer: the threads together try to add
// more items than allowed, so they race for the last free places.
TYPED_TEST(RbacShardedHashMapTest,
           never_exceeds_maximal_number_of_items_with_several_threads) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, 500);

  {
    auto threads = std::vector<std::jthread>{};
    for (auto threadIndex = size_t{0}; threadIndex < 8; threadIndex++) {
      threads.emplace_back([&, threadIndex] {
        for (auto index = threadIndex * 1000; index < (threadIndex + 1) * 1000;
             index++) {
          hashMap.put(keyFor(index), valueFor(index));
          EXPECT_LE(hashMap.size(), 500);
        }
      });
    }
  }  // joins all threads

  EXPECT_EQ(hashMap.size(), 500);
  auto storedItems = size_t{0};
  for (auto index = size_t{0}; index < 8000; index++) {
    if (hashMap.get(keyFor(index)).has_value()) {
      storedItems++;
    }
  }
  EXPECT_EQ(storedItems, 500);
}

// Mainly a target for the thread sanitizer: every thread adds its own items,
// so different shards are locked exclusively at the same time.
TYPED_TEST(RbacShardedHashMapTest, keeps_all_items_put_by_several_threads) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = TypeParam(clock, timings, maxItems);

  {
    auto threads = std::vector<std::jthread>{};
    for (auto threadIndex = size_t{0}; threadIndex < 8; threadIndex++) {
      threads.emplace_back([&, threadIndex] {
        for (auto index = threadIndex * 1000; index < (threadIndex + 1) * 1000;
             index++) {
          hashMap.put(keyFor(index), valueFor(index));
        }
      });
    }
  }  // joins all threads

  EXPECT_EQ(hashMap.size(), 8000);
  for (auto index = size_t{0}; index < 8000; index++) {
    EXPECT_EQ(hashMap.get(keyFor(index)), std::optional<bool>{valueFor(index)});
  }
}

// payload of sharded hash map

TEST(RbacShardedHashMapPayloadTest, keeps_allowed_item_and_its_creation_time) {
  auto const created = clock::Clock::now();
  auto const snapshot = decodePayload(
      encodePayload(HashMap::ValueSnapshot{.value = true, .created = created}));
  EXPECT_TRUE(snapshot.value);
  EXPECT_EQ(snapshot.created, created);
}

TEST(RbacShardedHashMapPayloadTest, keeps_denied_item_and_its_creation_time) {
  auto const created = clock::Clock::now();
  auto const snapshot = decodePayload(encodePayload(
      HashMap::ValueSnapshot{.value = false, .created = created}));
  EXPECT_FALSE(snapshot.value);
  EXPECT_EQ(snapshot.created, created);
}

TEST(RbacShardedHashMapPayloadTest, keeps_creation_time_before_clock_epoch) {
  auto const created = clock::TimePoint{} - 5s;
  auto const snapshot = decodePayload(
      encodePayload(HashMap::ValueSnapshot{.value = true, .created = created}));
  EXPECT_TRUE(snapshot.value);
  EXPECT_EQ(snapshot.created, created);
}

TEST(RbacShardedHashMapPayloadTest, differs_for_different_items) {
  auto const created = clock::Clock::now();
  EXPECT_NE(
      encodePayload(HashMap::ValueSnapshot{.value = true, .created = created}),
      encodePayload(
          HashMap::ValueSnapshot{.value = false, .created = created}));
  EXPECT_NE(
      encodePayload(HashMap::ValueSnapshot{.value = true, .created = created}),
      encodePayload(HashMap::ValueSnapshot{
          .value = true, .created = created + clock::Duration{1}}));
}

}  // namespace

}  // namespace arangodb::rbac
