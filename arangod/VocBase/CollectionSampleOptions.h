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

#include "Basics/ResultT.h"

#include <velocypack/Builder.h>
#include <velocypack/Slice.h>

#include <cstdint>
#include <string>

namespace arangodb {

enum class CollectionSampleFormat { kKeys };

struct CollectionSampleOptions {
  CollectionSampleFormat format = CollectionSampleFormat::kKeys;
  std::uint64_t seed = 0;
  std::uint64_t count = 0;

  friend auto operator==(CollectionSampleOptions const&,
                         CollectionSampleOptions const&) -> bool = default;
};

auto formatSampleSeed(std::uint64_t seed) -> std::string;

struct CollectionSampleLimits {
  // 0 means no limit.
  std::uint64_t maxCount;
};

// `defaultSeed` is the seed of a request that does not set one.
auto parseCollectionSampleRequest(velocypack::Slice body,
                                  CollectionSampleLimits const& limits,
                                  std::uint64_t defaultSeed)
    -> ResultT<CollectionSampleOptions>;

auto buildShardSampleBody(CollectionSampleOptions const& options)
    -> velocypack::Builder;

}  // namespace arangodb
