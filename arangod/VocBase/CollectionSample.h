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

#include <velocypack/String.h>
#include <velocypack/velocypack-common.h>

#include <cstdint>
#include <optional>
#include <string_view>

namespace arangodb {

enum class CollectionSampleFormat { kKeys };

enum class CollectionSampleMethod { kBottomK, kReservoir };

struct CollectionSampleOptions {
  CollectionSampleFormat format = CollectionSampleFormat::kKeys;
  CollectionSampleMethod method = CollectionSampleMethod::kBottomK;
  std::uint64_t seed = 0;
  std::uint64_t count = 0;
  // only for kReservoir, where default is true
  std::optional<bool> shuffle;

  friend auto operator==(CollectionSampleOptions const&,
                         CollectionSampleOptions const&) -> bool = default;
};

// The rank of a key in a bottom-k sample. XXH64 is specified to the bit, so a
// seed selects the same keys on every platform and build, and the
// Coordinator computes the same ranks as the DB-Servers.
inline auto calcCollectionSampleRank(std::uint64_t seed, std::string_view key)
    -> std::uint64_t {
  return VELOCYPACK_HASH(key.data(), key.size(), seed);
}

struct CollectionSample {
  VPackString entries;
  std::uint64_t scannedEntries = 0;
};

}  // namespace arangodb
