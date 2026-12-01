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

#include "Auth/Rbac/Backend.h"
#include "Auth/Rbac/Cache.h"
#include "Auth/Rbac/ConcurrentBooleanCache.h"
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
struct CacheImpl : Cache {
 public:
  CacheImpl(std::unique_ptr<Backend> backend) : _backend{std::move(backend)} {}
  auto lookup(JwtToken const& token, RequestItems const& items)
      -> ResultT<std::unordered_map<RequestItem, bool>> override;

 private:
  ConcurrentBooleanCache<Key, 5> _cache;
  std::unique_ptr<Backend> _backend;
};

}  // namespace arangodb::rbac
