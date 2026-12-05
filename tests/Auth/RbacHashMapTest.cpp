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

#include "Auth/Rbac/SimpleHashMap.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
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
 * Creates an entry that was used late enough in its lifetime to be refreshed
 */
auto usedEntry(clock::TimePoint creationTime) -> HashMap::Entry {
  return HashMap::Entry{
      .value = true,
      .created = creationTime,
      .lastUsed = creationTime + HashMap::kItemRefreshWhenUsedAfter};
}

/**
 * Converts keys to a set, to compare them independent of their order
 */
auto asSet(std::vector<Key> const& keys) -> std::unordered_set<Key> {
  return std::unordered_set<Key>(keys.begin(), keys.end());
}

// get

TEST(RbacHashMapTest, gives_existing_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto allowedKey = Key{"token", "db:read", "db:collection"};
  auto deniedKey = Key{"token", "db:write", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {allowedKey,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}},
          {deniedKey,
           HashMap::Entry{
               .value = false, .created = origin, .lastUsed = origin}}},
      clock);
  EXPECT_EQ(hashMap.get(allowedKey), std::optional<bool>{true});
  EXPECT_EQ(hashMap.get(deniedKey), std::optional<bool>{false});
}

TEST(RbacHashMapTest, cannot_return_non_existing_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock);
  auto otherTokenKey = Key{"other_token", "db:read", "db:collection"};
  EXPECT_FALSE(hashMap.get(otherTokenKey).has_value());
  auto otherActionKey = Key{"token", "db:write", "db:collection"};
  EXPECT_FALSE(hashMap.get(otherActionKey).has_value());
  auto otherResourceKey = Key{"token", "db:read", "db:database"};
  EXPECT_FALSE(hashMap.get(otherResourceKey).has_value());
}

TEST(RbacHashMapTest, gives_only_non_expired_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock);

  // not yet expired
  clock.set(origin + HashMap::kItemLifetime - 1s);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // just expired (using the item before did not extend its lifetime)
  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_FALSE(hashMap.get(key).has_value());

  // long expired
  clock.set(origin + HashMap::kItemLifetime + 20s);
  EXPECT_FALSE(hashMap.get(key).has_value());
}

TEST(RbacHashMapTest, updates_last_used_when_requesting_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {key, HashMap::Entry{.value = true,
                               .created = origin,
                               .lastUsed = origin}}},  // last used when created
      clock);

  // old enough but not recently used: not refreshable
  clock.set(origin + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // use item at threshold for last used
  clock.set(origin + HashMap::kItemRefreshWhenUsedAfter);
  hashMap.get(key);

  // now it is refreshable
  clock.set(origin + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{key}));
}

// put

TEST(RbacHashMapTest, adds_new_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = SimpleHashMap(clock);
  auto allowedKey = Key{"token", "db:read", "db:collection"};
  auto deniedKey = Key{"token", "db:write", "db:collection"};

  hashMap.put(allowedKey, true);
  hashMap.put(deniedKey, false);

  EXPECT_EQ(hashMap.size(), 2);
  EXPECT_EQ(hashMap.get(allowedKey), std::optional<bool>{true});
  EXPECT_EQ(hashMap.get(deniedKey), std::optional<bool>{false});
}

TEST(RbacHashMapTest, updates_existing_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock);

  hashMap.put(key, false);

  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{false});
}

TEST(RbacHashMapTest, updates_creation_time_when_updating_an_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock);

  clock.set(origin + 30s);
  hashMap.put(key, true);

  // still alive after original lifetime
  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // expires after lifetime counted from update
  clock.set(origin + 30s + HashMap::kItemLifetime);
  EXPECT_FALSE(hashMap.get(key).has_value());
}

TEST(RbacHashMapTest, resets_last_used_when_updating_an_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{{key, usedEntry(origin)}}, clock);

  // is refreshable before update
  auto const updateTime = origin + HashMap::kItemEarliestRefresh;
  clock.set(updateTime);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{key}));

  hashMap.put(key, true);

  // old enough after update but not used since: not refreshable
  clock.set(updateTime + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

TEST(RbacHashMapTest, makes_expired_item_available_again_when_updating_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock);

  // expired
  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_FALSE(hashMap.get(key).has_value());

  hashMap.put(key, false);

  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{false});
}

TEST(RbacHashMapTest, item_is_not_refreshable_directly_after_adding_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto hashMap = SimpleHashMap(clock);
  auto key = Key{"token", "db:read", "db:collection"};

  hashMap.put(key, true);

  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

TEST(RbacHashMapTest, item_is_not_refreshable_directly_after_updating_it) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{{key, usedEntry(origin)}}, clock);

  // is refreshable before update
  clock.set(origin + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{key}));

  hashMap.put(key, true);

  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
}

// refreshable keys

TEST(RbacHashMapTest, refreshable_keys_have_already_a_certain_lifetime) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock);

  // not refreshable directly at creation time
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // not refreshable just before refreshable threshold
  clock.set(origin + HashMap::kItemEarliestRefresh - 1s);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));

  // just refreshable
  clock.set(origin + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "db:read", "db:collection"}}));
}

TEST(RbacHashMapTest, refreshable_keys_are_items_recently_used) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           HashMap::Entry{.value = true,
                          .created = origin,
                          .lastUsed = origin}},  // last used when created
          {Key{"token", "B", "db:collection"},
           HashMap::Entry{.value = true,
                          .created = origin,
                          .lastUsed = origin +
                                      HashMap::kItemRefreshWhenUsedAfter -
                                      1s}},  // last used just before threshold
          {Key{"token", "C", "db:collection"},
           HashMap::Entry{
               .value = true,
               .created = origin,
               .lastUsed = origin + HashMap::kItemRefreshWhenUsedAfter}}},
      clock);

  // all items are old enough, only C was used recently enough
  clock.set(origin + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "C", "db:collection"}}));
}

TEST(RbacHashMapTest, refreshable_keys_are_not_expired) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "db:read", "db:collection"}, usedEntry(origin)}},
      clock);

  // still refreshable just before lifetime ends
  clock.set(origin + HashMap::kItemLifetime - 1s);
  EXPECT_EQ(hashMap.allRefreshableKeys(),
            (std::vector<Key>{Key{"token", "db:read", "db:collection"}}));

  // expired: not refreshable any more, only waits for garbage collection
  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_EQ(hashMap.allRefreshableKeys(), (std::vector<Key>{}));
  EXPECT_EQ(hashMap.size(), 1);
}

TEST(RbacHashMapTest, gives_all_refreshable_keys) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"}, usedEntry(origin - 5s)},
          {Key{"token", "B", "db:collection"},
           usedEntry(origin + 5s)},  // youngest
          {Key{"other_token", "C", "db:collection"}, usedEntry(origin)}},
      clock);

  // set time such that A and C are refreshable
  clock.set(origin + HashMap::kItemEarliestRefresh);
  EXPECT_EQ(
      asSet(hashMap.allRefreshableKeys()),
      (std::unordered_set<Key>{Key{"token", "A", "db:collection"},
                               Key{"other_token", "C", "db:collection"}}));
}

// gc and size

TEST(RbacHashMapTest, garbage_collection_keeps_non_expired_item) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto key = Key{"token", "db:read", "db:collection"};
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {key,
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}}},
      clock);

  // does not delete before lifetime ends
  clock.set(origin + HashMap::kItemLifetime - 1s);
  EXPECT_EQ(hashMap.gc(), 0);
  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(key), std::optional<bool>{true});

  // deletes at lifetime end
  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_EQ(hashMap.gc(), 1);
  EXPECT_EQ(hashMap.size(), 0);
}

TEST(RbacHashMapTest, garbage_collection_deletes_all_expired_items) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto youngestKey = Key{"token", "B", "db:collection"};
  auto hashMap = SimpleHashMap(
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
      clock);

  // set time such that A and C are expired
  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_EQ(hashMap.gc(), 2);
  EXPECT_EQ(hashMap.size(), 1);
  EXPECT_EQ(hashMap.get(youngestKey), std::optional<bool>{true});

  // nothing left to delete
  EXPECT_EQ(hashMap.gc(), 0);
}

TEST(RbacHashMapTest, size_includes_expired_items_until_garbage_collection) {
  auto clock = FixedClock{clock::Clock::now()};
  auto const origin = clock.now();
  auto hashMap = SimpleHashMap(
      std::unordered_map<Key, HashMap::Entry>{
          {Key{"token", "A", "db:collection"},
           HashMap::Entry{
               .value = true, .created = origin, .lastUsed = origin}},
          {Key{"token", "B", "db:collection"},
           HashMap::Entry{
               .value = false, .created = origin, .lastUsed = origin}}},
      clock);
  EXPECT_EQ(hashMap.size(), 2);

  clock.set(origin + HashMap::kItemLifetime);
  EXPECT_EQ(hashMap.size(), 2);
}

// concurrency

// Mainly a target for the thread sanitizer: threads advance the clock while
// they work, so items expire, become refreshable and get garbage collected
// during the run.
TEST(RbacHashMapTest, stays_consistent_when_used_by_several_threads) {
  auto clock = AdvancingClock{clock::Clock::now()};
  auto hashMap = SimpleHashMap(clock);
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

}  // namespace

}  // namespace arangodb::rbac
