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
#include "VocBase/CollectionSample.h"

#include "Sampling/Sampling.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

using namespace arangodb;

namespace {

// The keys "k0" to "k<size - 1>" with the lowest ranks, as numbers.
auto lowestRankedKeys(std::uint64_t seed, std::size_t size, std::size_t count)
    -> std::vector<std::uint64_t> {
  auto keys = std::vector<std::string>{};
  for (std::size_t i = 0; i < size; ++i) {
    keys.push_back("k" + std::to_string(i));
  }
  auto ranked = std::vector<sampling::RankedKey<std::string>>{};
  for (auto const& key : keys) {
    ranked.push_back({calcCollectionSampleRank(seed, key), key});
  }
  std::ranges::sort(ranked);
  auto numbers = std::vector<std::uint64_t>{};
  for (std::size_t i = 0; i < count; ++i) {
    numbers.push_back(std::stoull(ranked[i].key.substr(1)));
  }
  return numbers;
}

}  // namespace

// Published XXH64 test vectors.
TEST(CollectionSampleRankTest, is_seeded_xxh64) {
  EXPECT_EQ(0xEF46DB3751D8E999ULL, calcCollectionSampleRank(0, ""));
  EXPECT_EQ(0x44BC2CF5AD770999ULL, calcCollectionSampleRank(0, "abc"));
}

// The reference values were computed with an independent implementation of
// XXH64, checked against its published test vectors. They pin the keys that
// a seed selects on every platform and build.
TEST(CollectionSampleRankTest, matches_reference_sample) {
  EXPECT_EQ((std::vector<std::uint64_t>{47, 91, 65, 62, 22}),
            lowestRankedKeys(42, 100, 5));
  EXPECT_EQ((std::vector<std::uint64_t>{107, 495, 323, 869, 468, 64, 761, 112,
                                        388, 262}),
            lowestRankedKeys(7, 1000, 10));
}
