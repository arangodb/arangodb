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
#include <unordered_map>
#include <boost/container_hash/hash.hpp>

namespace arangodb::rbac {

struct Key {
  std::string token;
  std::string action;
  std::string resource;
  auto operator==(Key const& other) const -> bool = default;
};
}  // namespace arangodb::rbac

namespace std {
template<>
struct hash<arangodb::rbac::Key> {
  auto operator()(arangodb::rbac::Key const& x) const noexcept -> size_t {
    std::size_t seed = 0;
    boost::hash_combine(seed, x.token);
    boost::hash_combine(seed, x.action);
    boost::hash_combine(seed, x.resource);
    return seed;
  };
};

template<>
struct equal_to<arangodb::rbac::Key> {
  auto operator()(arangodb::rbac::Key const& left,
                  arangodb::rbac::Key const& right) const noexcept -> bool {
    return left == right;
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
  virtual auto get(Key const& key)
      -> std::optional<bool> = 0;  // get alive item
  // TODO put(Key, futures::Future<ValueSnapshot>)
  virtual auto put(Key const& key, bool value) -> void = 0;
  virtual auto allRefreshableKeys() -> std::vector<Key> = 0;
  virtual auto size() -> size_t = 0;
  virtual auto gc() -> size_t = 0;
};

}  // namespace arangodb::rbac
