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
#include "RestServer/CollectionSampleFeatureOptions.h"

#include "Basics/PhysicalMemory.h"

#include <algorithm>

namespace arangodb {
namespace {

// 10 % of the RAM that is left after 2 GiB for the rest of the server, and at
// least 256 MiB.
auto defaultMaxMemoryUsage() -> std::uint64_t {
  auto constexpr reserved = std::uint64_t{2} << 30;
  auto constexpr minimum = std::uint64_t{256} << 20;
  auto const physical = PhysicalMemory::getValue();
  if (physical <= reserved) {
    return minimum;
  }
  return std::max(minimum, (physical - reserved) / 10);
}

}  // namespace

CollectionSampleFeatureOptions::CollectionSampleFeatureOptions()
    : maxMemoryUsage(defaultMaxMemoryUsage()) {}

}  // namespace arangodb
