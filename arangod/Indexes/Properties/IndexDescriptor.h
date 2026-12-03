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

#include "Indexes/IndexType.h"
#include "Indexes/Properties/IndexCommonProperties.h"
#include "Indexes/Properties/VectorIndexDescriptor.h"

#include <type_traits>
#include <variant>

namespace arangodb {

// one alternative per index type
struct IndexDescriptor : std::variant<VectorIndexDescriptor> {
  using std::variant<VectorIndexDescriptor>::variant;

  IndexCommonProperties const& common() const {
    return std::visit([](auto const& d) -> auto const& { return d.common; },
                      *this);
  }

  IndexType type() const {
    return std::visit(
        [](auto const& d) { return std::decay_t<decltype(d)>::type; }, *this);
  }
};

}  // namespace arangodb
