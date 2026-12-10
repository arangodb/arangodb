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
#pragma once

#include "Auth/Rbac/Clock.h"
#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <boost/container_hash/hash.hpp>

namespace arangodb::rbac {

struct Key {
  std::string token;
  std::string action;
  std::string resource;
  auto operator==(Key const& other) const -> bool {
    // The token is compared last: it is by far the longest string, and keys
    // that are compared often belong to the same request and share it. They
    // then differ in the short resource or action, which is found faster.
    return resource == other.resource && action == other.action &&
           token == other.token;
  }
};
template<typename Inspector>
auto inspect(Inspector& f, Key& x) {
  return f.object(x).fields(f.field("token", x.token),
                            f.field("action", x.action),
                            f.field("resource", x.resource));
}

/**
 * Hashes the components of a key
 *
 * Key and KeyView both use this function, such that a key and a view on it
 * always have the same hash.
 */
inline auto hashKey(std::string_view token, std::string_view action,
                    std::string_view resource) noexcept -> std::size_t {
  auto seed = std::size_t{74329};
  boost::hash_combine(seed, std::hash<std::string_view>{}(token));
  boost::hash_combine(seed, std::hash<std::string_view>{}(action));
  boost::hash_combine(seed, std::hash<std::string_view>{}(resource));
  return seed;
}

/**
 * Non-owning key that knows its hash
 *
 * Used to request and update items in a hash map: the strings are not copied
 * and the hash is computed only once, when the view is created.
 *
 *   auto view = KeyView{"token", "db:read", "db:collection"};
 *   hashMap.get(view);
 *
 * The strings a view refers to have to outlive the view.
 */
struct KeyView {
  KeyView(std::string_view token, std::string_view action,
          std::string_view resource) noexcept
      : token{token},
        action{action},
        resource{resource},
        hash{hashKey(token, action, resource)} {}
  // implicit conversion is wanted: a key can be used wherever a view is
  // expected
  KeyView(Key const& key) noexcept
      : KeyView{key.token, key.action, key.resource} {}

  /**
   * Creates a key that owns copies of the strings of this view
   */
  auto toKey() const -> Key {
    return Key{.token = std::string{token},
               .action = std::string{action},
               .resource = std::string{resource}};
  }

  std::string_view token;
  std::string_view action;
  std::string_view resource;
  std::size_t hash;
};

}  // namespace arangodb::rbac

namespace std {
/**
 * Hash for a Key, that also accepts a KeyView
 *
 * Maps and sets with a Key can therefore be searched with a KeyView. For a
 * view, its already computed hash is used.
 */
template<>
struct hash<arangodb::rbac::Key> {
  using is_transparent = void;
  auto operator()(arangodb::rbac::Key const& key) const noexcept -> size_t {
    return arangodb::rbac::hashKey(key.token, key.action, key.resource);
  }
  auto operator()(arangodb::rbac::KeyView const& key) const noexcept -> size_t {
    return key.hash;
  }
};

/**
 * Equality for a Key, that also compares a Key with a KeyView
 */
template<>
struct equal_to<arangodb::rbac::Key> {
  using is_transparent = void;
  auto operator()(arangodb::rbac::Key const& left,
                  arangodb::rbac::Key const& right) const noexcept -> bool {
    return left == right;
  }
  auto operator()(arangodb::rbac::KeyView const& left,
                  arangodb::rbac::Key const& right) const noexcept -> bool {
    // token is compared last, see Key::operator==
    return left.resource == right.resource && left.action == right.action &&
           left.token == right.token;
  }
  auto operator()(arangodb::rbac::Key const& left,
                  arangodb::rbac::KeyView const& right) const noexcept -> bool {
    return (*this)(right, left);
  }
};
}  // namespace std

namespace arangodb::rbac {

using namespace std::chrono_literals;

struct HashMap {
  /**
   * Durations that define when an item expires and when it is refreshed
   *
   *   auto timings = HashMap::Timings::fromLifetime(60s);
   */
  struct Timings {
    // item cannot be used any more when it is older than this
    clock::Duration itemLifetime;
    // item can be refreshed when it is at least this old
    clock::Duration itemEarliestRefresh;
    // item is only refreshed if it was used when it was at least this old
    clock::Duration itemRefreshWhenUsedAfter;

    /**
     * Creates timings where the refresh thresholds are derived from the
     * given lifetime
     */
    static auto fromLifetime(clock::Duration itemLifetime) noexcept -> Timings {
      return Timings{.itemLifetime = itemLifetime,
                     .itemEarliestRefresh = itemLifetime * 5 / 6,
                     .itemRefreshWhenUsedAfter = itemLifetime / 2};
    }

    /**
     * Gives how often refresh has to run to not miss a refreshable item
     *
     * Refresh runs twice in the time span in which an item is refreshable. It
     * never runs more often than every 100ms, with a very short lifetime
     * items can therefore expire without being refreshed.
     */
    auto maintenanceInterval() const noexcept -> clock::Duration {
      return std::max((itemLifetime - itemEarliestRefresh) / 2,
                      clock::Duration{100ms});
    }

    /**
     * Tells if an item created at the given time is not yet expired
     */
    auto isAlive(clock::TimePoint created, clock::TimePoint now) const noexcept
        -> bool {
      return created + itemLifetime > now;
    }

    /**
     * Tells if an item should be refreshed
     *
     * An item is refreshable if it is not yet expired, old enough and was
     * used late enough in its lifetime.
     */
    auto isRefreshable(clock::TimePoint created, clock::TimePoint lastUsed,
                       clock::TimePoint now) const noexcept -> bool {
      return
          // expired items are not refreshed, they only wait for gc
          isAlive(created, now) &&
          // make sure that item is old enough to be refreshable
          now >= created + itemEarliestRefresh &&
          // make sure that item was used after threshold
          lastUsed >= created + itemRefreshWhenUsedAfter;
    }
  };

  struct Entry {
    bool value;
    clock::TimePoint created;
    clock::TimePoint lastUsed;
  };

  struct ValueSnapshot {
    bool value;
    clock::TimePoint created;
  };
  // TODO returns std::optional<futures::Future<ValueSnapshot>>
  //      - start of future: get timepoint for created
  //      - we always request several values, have to create a future for each
  //        value
  //      - probably have to use std::shared_ptr for payload
  virtual ~HashMap() = default;
  virtual auto get(KeyView const& key)
      -> std::optional<bool> = 0;  // get alive item
  // TODO put(Key, futures::Future<ValueSnapshot>)
  virtual auto put(KeyView const& key, bool value) -> void = 0;
  virtual auto allRefreshableKeys() -> std::vector<Key> = 0;
  virtual auto size() -> size_t = 0;
  virtual auto gc() -> size_t = 0;
};

}  // namespace arangodb::rbac
