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

namespace arangodb::rbac {

struct CacheImpl : Cache {
 public:
  CacheImpl(std::unique_ptr<Backend> backend) : _backend{std::move(backend)} {}
  auto lookup(JwtToken const&, Backend::RequestItems const&)
      -> ResultT<std::vector<bool>> override {
    return {};
  }

 private:
  std::unique_ptr<Backend> _backend;
};

}  // namespace arangodb::rbac
