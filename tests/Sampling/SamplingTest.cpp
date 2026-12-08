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
#include "Sampling/Sampling.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <map>
#include <vector>

using namespace arangodb::sampling;

namespace {

// Returns how many values `after` has drawn since `before`. std::mt19937_64
// compares equal only when the internal state matches, so this walks a copy
// of `before` forward until it reaches `after`.
auto countDraws(SampleGenerator before, SampleGenerator const& after,
                int limit = 100000) -> int {
  for (int draws = 0; draws <= limit; ++draws) {
    if (before == after) {
      return draws;
    }
    before.discard(1);
  }
  return -1;
}

}  // namespace

TEST(UniformBelowTest, bound_1_always_returns_0) {
  auto rng = SampleGenerator{1};
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(0U, calcUniformBelow(rng, 1));
  }
}

TEST(UniformBelowTest, results_are_below_bound) {
  auto rng = SampleGenerator{2};
  for (auto const bound : {2ULL, 3ULL, 7ULL, 1000ULL, (1ULL << 63) + 1}) {
    for (int i = 0; i < 1000; ++i) {
      EXPECT_LT(calcUniformBelow(rng, bound), bound);
    }
  }
}

// For bound 3 * 2^62, the high bits of the product are floor(3 * x / 4)
// scaled to 64 bits. Without rejection, results with r % 3 == 0 would get
// half of all draws instead of a third. About half of the draws hit the
// rejection path for this bound.
TEST(UniformBelowTest, rejection_removes_bias) {
  constexpr auto bound = 3ULL << 62;
  constexpr auto draws = 30000;
  auto rng = SampleGenerator{4};
  auto byRemainder = std::array<int, 3>{};
  for (int i = 0; i < draws; ++i) {
    ++byRemainder[calcUniformBelow(rng, bound) % 3];
  }
  // Expected 10000 each, standard deviation about 82.
  for (auto const count : byRemainder) {
    EXPECT_NEAR(10000, count, 500);
  }
}

// The reference values were computed with an independent implementation of
// mt19937_64 and the bounded draw. They pin the sequence that the sampling
// contract relies on.
TEST(UniformBelowTest, matches_reference_sequence) {
  auto rng = SampleGenerator{42};
  auto values = std::vector<std::uint64_t>{};
  for (int i = 0; i < 10; ++i) {
    values.push_back(calcUniformBelow(rng, 10));
  }
  EXPECT_EQ((std::vector<std::uint64_t>{7, 6, 7, 1, 9, 0, 5, 3, 2, 3}), values);
}

TEST(UniformBelowTest, all_values_are_equally_likely) {
  constexpr auto bound = std::size_t{6};
  constexpr auto draws = 60000;
  auto rng = SampleGenerator{3};
  auto counts = std::array<int, bound>{};
  for (int i = 0; i < draws; ++i) {
    ++counts[calcUniformBelow(rng, bound)];
  }
  // Expected 10000 per value, standard deviation about 91.
  for (auto const count : counts) {
    EXPECT_NEAR(10000, count, 600);
  }
}

TEST(UniformOpenUnitTest, stays_strictly_between_0_and_1) {
  EXPECT_GT(calcOpenUnitFromBits(0), 0.0);
  EXPECT_LT(calcOpenUnitFromBits(std::numeric_limits<std::uint64_t>::max()),
            1.0);
}

namespace {

// Behaves like an index iterator: `current` returns a view into storage that
// the cursor owns. The cursor counts the entries it moved over.
struct KeyCursor {
  std::vector<std::string> keys;
  std::size_t position = 0;
  std::uint64_t entriesRead = 0;
};

}  // namespace

template<>
struct arangodb::sampling::SampleCursorTraits<KeyCursor> {
  using value_type = std::string_view;

  static auto hasEntry(KeyCursor const& cursor) -> bool {
    return cursor.position < cursor.keys.size();
  }
  static auto current(KeyCursor const& cursor) -> std::string_view {
    return cursor.keys[cursor.position];
  }
  static auto skip(KeyCursor& cursor, std::uint64_t count) -> void {
    auto const left = cursor.keys.size() - cursor.position;
    auto const moved =
        static_cast<std::size_t>(std::min<std::uint64_t>(count, left));
    cursor.position += moved;
    cursor.entriesRead += moved;
  }
};

static_assert(SampleCursor<KeyCursor>);
static_assert(!SampleCursor<std::vector<std::string>>);

namespace {

auto makeCursor(std::size_t size) -> KeyCursor {
  auto cursor = KeyCursor{};
  for (std::size_t i = 0; i < size; ++i) {
    cursor.keys.push_back("k" + std::to_string(i));
  }
  return cursor;
}

auto keyNumbers(std::vector<std::string> const& keys)
    -> std::vector<std::uint64_t> {
  auto numbers = std::vector<std::uint64_t>{};
  for (auto const& key : keys) {
    numbers.push_back(std::stoull(key.substr(1)));
  }
  return numbers;
}

auto sampleKeys(SampleGenerator& rng, std::size_t size, std::uint64_t count)
    -> std::vector<std::uint64_t> {
  auto cursor = makeCursor(size);
  return keyNumbers(sampleReservoir<std::string>(rng, cursor, count));
}

}  // namespace

TEST(ReservoirTest, count_0_gives_empty_sample) {
  auto rng = SampleGenerator{1};
  EXPECT_TRUE(sampleKeys(rng, 10, 0).empty());
}

TEST(ReservoirTest, empty_cursor_gives_empty_sample) {
  auto rng = SampleGenerator{1};
  EXPECT_TRUE(sampleKeys(rng, 0, 10).empty());
}

TEST(ReservoirTest, count_at_least_size_takes_all_in_order) {
  for (auto const count : {5ULL, 6ULL, 1000ULL}) {
    auto rng = SampleGenerator{1};
    EXPECT_EQ((std::vector<std::uint64_t>{0, 1, 2, 3, 4}),
              sampleKeys(rng, 5, count));
  }
}

TEST(ReservoirTest, sample_is_distinct_and_has_requested_size) {
  for (std::uint64_t seed = 0; seed < 100; ++seed) {
    auto rng = SampleGenerator{seed};
    auto sample = sampleKeys(rng, 60, 50);
    EXPECT_EQ(50U, sample.size());
    std::ranges::sort(sample);
    EXPECT_EQ(sample.end(), std::ranges::adjacent_find(sample));
    EXPECT_LT(sample.back(), 60U);
  }
}

TEST(ReservoirTest, reads_every_entry_once) {
  auto rng = SampleGenerator{3};
  auto cursor = makeCursor(1000);
  sampleReservoir<std::string>(rng, cursor, 10);
  EXPECT_EQ(1000U, cursor.entriesRead);
}

TEST(ReservoirTest, draws_far_fewer_numbers_than_entries) {
  auto const before = SampleGenerator{1};
  auto rng = before;
  auto cursor = makeCursor(100000);
  sampleReservoir<std::string>(rng, cursor, 10);
  // About 3 * 10 * ln(100000 / 10) = 276 draws are expected.
  auto const draws = countDraws(before, rng);
  EXPECT_GT(draws, 0);
  EXPECT_LT(draws, 1000);
}

TEST(ReservoirTest, same_seed_gives_same_sample) {
  auto first = SampleGenerator{99};
  auto second = SampleGenerator{99};
  EXPECT_EQ(sampleKeys(first, 10000, 20), sampleKeys(second, 10000, 20));
}

// The reference values were computed with an independent implementation of
// mt19937_64, the bounded draw and Algorithm L. They pin the sequence that
// the sampling contract relies on.
TEST(ReservoirTest, matches_reference_sample) {
  auto rng42 = SampleGenerator{42};
  EXPECT_EQ((std::vector<std::uint64_t>{57, 8, 54, 70, 16}),
            sampleKeys(rng42, 100, 5));

  auto rng7 = SampleGenerator{7};
  EXPECT_EQ((std::vector<std::uint64_t>{300, 211, 857, 665, 846, 481, 179, 93,
                                        35, 420}),
            sampleKeys(rng7, 1000, 10));
}

namespace {

// Holds the key numbers instead of the keys and counts the replacements,
// like a reservoir that tracks the memory of its entries.
struct NumberReservoir {
  std::vector<std::uint64_t> numbers;
  std::uint64_t replaced = 0;

  auto size() const -> std::size_t { return numbers.size(); }
  auto push_back(std::string_view key) -> void {
    numbers.push_back(std::stoull(std::string{key.substr(1)}));
  }
  auto replace(std::size_t index, std::string_view key) -> void {
    numbers[index] = std::stoull(std::string{key.substr(1)});
    ++replaced;
  }
};

}  // namespace

static_assert(SampleReservoir<NumberReservoir, std::string_view>);
static_assert(!SampleReservoir<std::vector<std::string>, std::string_view>);

TEST(ReservoirTest, custom_reservoir_gives_same_sample_as_vector) {
  auto first = SampleGenerator{42};
  auto second = SampleGenerator{42};
  auto cursor = makeCursor(10000);
  auto reservoir = NumberReservoir{};
  fillReservoir(first, cursor, 20, reservoir);
  EXPECT_EQ(sampleKeys(second, 10000, 20), reservoir.numbers);
  EXPECT_GT(reservoir.replaced, 0U);
}

// The entries after the initial fill are only reached through skips, so the
// tail of the cursor is where a wrong skip length would show up.
TEST(ReservoirTest, every_entry_is_equally_likely) {
  constexpr auto size = std::size_t{30};
  constexpr auto count = std::uint64_t{3};
  constexpr auto trials = 30000;
  auto rng = SampleGenerator{11};
  auto picks = std::vector<int>(size, 0);
  for (int i = 0; i < trials; ++i) {
    for (auto const key : sampleKeys(rng, size, count)) {
      ++picks[key];
    }
  }
  // Expected 3000 per entry, standard deviation about 52.
  for (auto const pickCount : picks) {
    EXPECT_NEAR(3000, pickCount, 300);
  }
}

// A method can give each entry the right probability and still prefer some
// combinations. Every pair must have the same probability.
TEST(ReservoirTest, every_pair_is_equally_likely) {
  constexpr auto size = std::size_t{6};
  constexpr auto trials = 30000;
  auto rng = SampleGenerator{12};
  auto pairs = std::vector<int>(size * size, 0);
  for (int i = 0; i < trials; ++i) {
    auto sample = sampleKeys(rng, size, 2);
    std::ranges::sort(sample);
    ++pairs[sample[0] * size + sample[1]];
  }
  // 15 possible pairs, expected 2000 each, standard deviation about 43.
  for (std::size_t low = 0; low < size; ++low) {
    for (auto high = low + 1; high < size; ++high) {
      EXPECT_NEAR(2000, pairs[low * size + high], 300);
    }
  }
}

namespace {

auto shuffled(std::uint64_t seed, std::vector<int> entries)
    -> std::vector<int> {
  auto rng = SampleGenerator{seed};
  shuffle(rng, std::span{entries});
  return entries;
}

}  // namespace

TEST(ShuffleTest, keeps_the_entries) {
  auto entries = shuffled(5, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
  std::ranges::sort(entries);
  EXPECT_EQ((std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}), entries);
}

TEST(ShuffleTest, empty_and_single_entry_need_no_draws) {
  auto const before = SampleGenerator{1};
  auto rng = before;
  auto none = std::vector<int>{};
  auto one = std::vector<int>{7};
  shuffle(rng, std::span{none});
  shuffle(rng, std::span{one});
  EXPECT_EQ(0, countDraws(before, rng));
  EXPECT_EQ((std::vector<int>{7}), one);
}

TEST(ShuffleTest, same_seed_gives_same_order) {
  auto const entries = std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7};
  EXPECT_EQ(shuffled(3, entries), shuffled(3, entries));
}

// The reference values were computed with an independent implementation of
// mt19937_64, the bounded draw and Fisher-Yates.
TEST(ShuffleTest, matches_reference_order) {
  EXPECT_EQ((std::vector<int>{3, 4, 1, 2, 9, 8, 0, 6, 5, 7}),
            shuffled(42, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
  EXPECT_EQ((std::vector<int>{2, 1, 0, 4, 3}), shuffled(7, {0, 1, 2, 3, 4}));
}

TEST(ShuffleTest, every_permutation_is_equally_likely) {
  constexpr auto runs = 60000;
  auto counts = std::map<std::vector<int>, int>{};
  auto rng = SampleGenerator{11};
  for (int run = 0; run < runs; ++run) {
    auto entries = std::vector<int>{0, 1, 2};
    shuffle(rng, std::span{entries});
    ++counts[entries];
  }
  ASSERT_EQ(6U, counts.size());
  // Each permutation is expected 10000 times, with a standard deviation of
  // about 91.
  for (auto const& [permutation, count] : counts) {
    EXPECT_NEAR(10000, count, 500);
  }
}

TEST(ShardSplitTest, plan_has_one_entry_per_shard) {
  auto rng = SampleGenerator{1};
  auto const sizes = std::vector<std::uint64_t>{5, 0, 20, 1};
  auto const plan = planShardSamples(rng, 10, sizes);
  EXPECT_EQ(4U, plan.size());
  EXPECT_EQ(0U, plan[1].count);
}

TEST(ShardSplitTest, plan_counts_add_up_to_requested_count) {
  auto const sizes = std::vector<std::uint64_t>{100, 3, 0, 57};
  for (std::uint64_t seed = 0; seed < 50; ++seed) {
    auto rng = SampleGenerator{seed};
    auto total = std::uint64_t{0};
    auto const plan = planShardSamples(rng, 40, sizes);
    for (std::size_t shard = 0; shard < plan.size(); ++shard) {
      EXPECT_LE(plan[shard].count, sizes[shard]);
      total += plan[shard].count;
    }
    EXPECT_EQ(40U, total);
  }
}

TEST(ShardSplitTest, count_above_total_takes_every_shard_completely) {
  auto rng = SampleGenerator{3};
  auto const sizes = std::vector<std::uint64_t>{4, 0, 9};
  auto const plan = planShardSamples(rng, 1000, sizes);
  EXPECT_EQ(4U, plan[0].count);
  EXPECT_EQ(0U, plan[1].count);
  EXPECT_EQ(9U, plan[2].count);
}

TEST(ShardSplitTest, matches_reference_plan) {
  auto rng = SampleGenerator{8};
  auto const sizes = std::vector<std::uint64_t>{4, 0, 7, 1};
  EXPECT_EQ(
      (std::vector<ShardSample>{{.count = 1, .seed = 11817613494974652786ULL},
                                {.count = 0, .seed = 5684519559191850188ULL},
                                {.count = 3, .seed = 8542226530492980114ULL},
                                {.count = 1, .seed = 15212179944128918251ULL}}),
      planShardSamples(rng, 5, sizes));
}

TEST(ShardSplitTest, draws_once_per_document_and_once_per_seed) {
  auto const before = SampleGenerator{1};
  auto rng = before;
  auto const sizes = std::vector<std::uint64_t>{100, 0, 50};
  planShardSamples(rng, 20, sizes);
  EXPECT_EQ(20 + 3, countDraws(before, rng));
}

TEST(ShardSplitTest, same_seed_gives_same_plan) {
  auto const sizes = std::vector<std::uint64_t>{10, 20, 30};
  auto first = SampleGenerator{17};
  auto second = SampleGenerator{17};
  EXPECT_EQ(planShardSamples(first, 12, sizes),
            planShardSamples(second, 12, sizes));
}

TEST(ShardSplitTest, shard_seeds_differ) {
  auto rng = SampleGenerator{4};
  auto const sizes = std::vector<std::uint64_t>{10, 10, 10};
  auto const plan = planShardSamples(rng, 10, sizes);
  EXPECT_NE(plan[0].seed, plan[1].seed);
  EXPECT_NE(plan[1].seed, plan[2].seed);
  EXPECT_NE(plan[0].seed, plan[2].seed);
}

TEST(ShardSplitTest, shares_follow_shard_sizes) {
  constexpr auto trials = 2000;
  auto const sizes = std::vector<std::uint64_t>{900, 100};
  auto rng = SampleGenerator{5};
  auto smallShardPicks = std::uint64_t{0};
  for (int i = 0; i < trials; ++i) {
    smallShardPicks += planShardSamples(rng, 10, sizes)[1].count;
  }
  // Expected 2000 of 20000 picks, standard deviation about 42.
  EXPECT_NEAR(2000.0, static_cast<double>(smallShardPicks), 300.0);
}

namespace {

// The same steps as a coordinator followed by one DB server per shard. Shard
// i holds the documents with the global numbers after those of shard i - 1.
auto sampleCluster(std::uint64_t seed, std::uint64_t count,
                   std::vector<std::uint64_t> const& sizes)
    -> std::vector<std::uint64_t> {
  auto coordinatorRng = SampleGenerator{seed};
  auto const plan = planShardSamples(coordinatorRng, count, sizes);

  auto result = std::vector<std::uint64_t>{};
  auto firstDocument = std::uint64_t{0};
  for (std::size_t shard = 0; shard < sizes.size(); ++shard) {
    auto shardRng = SampleGenerator{plan[shard].seed};
    for (auto const local :
         sampleKeys(shardRng, sizes[shard], plan[shard].count)) {
      result.push_back(firstDocument + local);
    }
    firstDocument += sizes[shard];
  }
  return result;
}

}  // namespace

TEST(SampleEndToEndTest, same_seed_gives_same_sample) {
  auto const sizes = std::vector<std::uint64_t>{30, 0, 12, 50};
  EXPECT_EQ(sampleCluster(123, 20, sizes), sampleCluster(123, 20, sizes));
}

TEST(SampleEndToEndTest, sample_has_requested_size_without_duplicates) {
  auto const sizes = std::vector<std::uint64_t>{30, 0, 12, 50};
  for (std::uint64_t seed = 0; seed < 50; ++seed) {
    auto sample = sampleCluster(seed, 20, sizes);
    EXPECT_EQ(20U, sample.size());
    std::ranges::sort(sample);
    EXPECT_EQ(sample.end(), std::ranges::adjacent_find(sample));
  }
}

// Splitting per shard and sampling each shard with its own seed must give
// every document the same probability, whatever the shard sizes are.
TEST(SampleEndToEndTest, every_document_is_equally_likely) {
  auto const sizes = std::vector<std::uint64_t>{12, 0, 5, 3};
  constexpr auto count = std::uint64_t{4};
  constexpr auto trials = 20000;

  auto picks = std::vector<int>(20, 0);
  for (std::uint64_t seed = 0; seed < trials; ++seed) {
    for (auto const document : sampleCluster(seed, count, sizes)) {
      ++picks[document];
    }
  }
  // Expected 4000 per document, standard deviation about 57.
  for (auto const pickCount : picks) {
    EXPECT_NEAR(4000, pickCount, 400);
  }
}
