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
#include "VocBase/CollectionSampleMemory.h"

#include "Basics/Exceptions.h"
#include "Basics/voc-errors.h"
#include "Metrics/Counter.h"
#include "Metrics/Gauge.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

using namespace arangodb;

namespace {

auto constexpr kChunk = CollectionSampleMemory::kChunkSize;

struct CollectionSampleMemoryTest : ::testing::Test {
  auto makeBudget(std::uint64_t limit) -> CollectionSampleMemoryBudget& {
    budget.emplace(limit, usage, limitReached);
    return *budget;
  }

  metrics::Gauge<std::uint64_t> usage{0, "usage", "", ""};
  metrics::Counter limitReached{0, "limit_reached", "", ""};
  std::optional<CollectionSampleMemoryBudget> budget;
};

auto expectResourceLimit(CollectionSampleMemory& memory, std::uint64_t bytes)
    -> void {
  try {
    memory.increase(bytes);
    FAIL() << "increase(" << bytes << ") did not throw";
  } catch (basics::Exception const& ex) {
    EXPECT_EQ(TRI_ERROR_RESOURCE_LIMIT, ex.code());
  }
}

}  // namespace

TEST_F(CollectionSampleMemoryTest, reserves_whole_chunks) {
  auto memory = CollectionSampleMemory{makeBudget(10 * kChunk)};
  memory.increase(1);
  EXPECT_EQ(1U, memory.used());
  EXPECT_EQ(kChunk, memory.reserved());
  EXPECT_EQ(kChunk, usage.load());

  memory.increase(kChunk);
  EXPECT_EQ(2 * kChunk, usage.load());
}

TEST_F(CollectionSampleMemoryTest,
       small_increases_within_a_chunk_reserve_once) {
  auto memory = CollectionSampleMemory{makeBudget(10 * kChunk)};
  for (int i = 0; i < 1000; ++i) {
    memory.increase(100);
  }
  EXPECT_EQ(kChunk, usage.load());
}

TEST_F(CollectionSampleMemoryTest, destructor_releases_everything) {
  auto& budget = makeBudget(10 * kChunk);
  {
    auto memory = CollectionSampleMemory{budget};
    memory.increase(3 * kChunk);
    EXPECT_EQ(3 * kChunk, usage.load());
  }
  EXPECT_EQ(0U, usage.load());
}

TEST_F(CollectionSampleMemoryTest, decrease_keeps_one_spare_chunk) {
  auto memory = CollectionSampleMemory{makeBudget(10 * kChunk)};
  memory.increase(5 * kChunk);
  memory.decrease(5 * kChunk);
  EXPECT_EQ(0U, memory.used());
  EXPECT_EQ(kChunk, usage.load());
}

TEST_F(CollectionSampleMemoryTest, increase_beyond_limit_throws_and_counts) {
  auto memory = CollectionSampleMemory{makeBudget(2 * kChunk)};
  memory.increase(kChunk);
  expectResourceLimit(memory, 2 * kChunk);
  EXPECT_EQ(1U, limitReached.load());
  EXPECT_EQ(kChunk, memory.used());
  EXPECT_EQ(kChunk, usage.load());
}

TEST_F(CollectionSampleMemoryTest, requests_share_the_limit) {
  auto& budget = makeBudget(3 * kChunk);
  auto first = CollectionSampleMemory{budget};
  auto second = CollectionSampleMemory{budget};
  first.increase(2 * kChunk);
  expectResourceLimit(second, 2 * kChunk);
  second.increase(kChunk);
  EXPECT_EQ(3 * kChunk, usage.load());
}

TEST_F(CollectionSampleMemoryTest, limit_zero_disables_limit) {
  auto& budget = makeBudget(0);
  {
    auto memory = CollectionSampleMemory{budget};
    auto constexpr bytes = std::uint64_t{1} << 62;
    memory.increase(bytes);
    EXPECT_EQ(bytes, usage.load());
  }
  EXPECT_EQ(0U, usage.load());
  EXPECT_EQ(0U, limitReached.load());
}

// Without a limit, the shared usage still must not wrap around.
TEST_F(CollectionSampleMemoryTest, limit_zero_rejects_overflowing_usage) {
  auto& budget = makeBudget(0);
  auto first = CollectionSampleMemory{budget};
  auto second = CollectionSampleMemory{budget};
  auto constexpr bytes = std::uint64_t{1} << 63;
  first.increase(bytes);
  expectResourceLimit(second, bytes);
  EXPECT_EQ(bytes, usage.load());
}

TEST_F(CollectionSampleMemoryTest, scope_releases_its_memory) {
  auto memory = CollectionSampleMemory{makeBudget(10 * kChunk)};
  memory.increase(10);
  {
    auto scope = CollectionSampleMemoryScope{memory};
    scope.increase(100);
    scope.increase(200);
    EXPECT_EQ(310U, memory.used());
  }
  EXPECT_EQ(10U, memory.used());
}

TEST_F(CollectionSampleMemoryTest, scope_does_not_track_a_failed_increase) {
  auto memory = CollectionSampleMemory{makeBudget(kChunk)};
  {
    auto scope = CollectionSampleMemoryScope{memory};
    scope.increase(10);
    EXPECT_THROW(scope.increase(2 * kChunk), basics::Exception);
  }
  EXPECT_EQ(0U, memory.used());
}
