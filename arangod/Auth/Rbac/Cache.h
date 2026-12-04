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

#include <vector>

#include "Auth/Rbac/Backend.h"
#include "Auth/Rbac/RequestItem.h"

namespace arangodb::rbac {

struct Cache {
  virtual ~Cache() = default;
  // TODO should to be async
  virtual auto lookup(JwtToken const&, RequestItems const&)
      -> ResultT<std::unordered_map<RequestItem, bool>> = 0;
  virtual auto refresh() -> size_t = 0;
  virtual auto gc() -> size_t = 0;
  virtual auto size() -> size_t = 0;
};

}  // namespace arangodb::rbac
