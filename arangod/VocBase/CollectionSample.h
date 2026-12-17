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

#include <velocypack/velocypack-common.h>

#include <cstdint>
#include <string_view>

namespace arangodb {

// The rank of a key in a bottom-k sample. XXH64 is specified bit-exact, so
// the sample is reproducible. Call XXH64 directly instead of VELOCYPACK_HASH,
// because the build configuration selects the algorithm behind that macro.
// DO NOT CHANGE.
inline auto calcCollectionSampleRank(std::uint64_t seed, std::string_view key)
    -> std::uint64_t {
  return VELOCYPACK_XXH64(key.data(), key.size(), seed);
}

struct CollectionSampleMetricsRecord {
  std::uint64_t scannedEntries = 0;
};

}  // namespace arangodb
