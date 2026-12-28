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
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace arangodb::sampling;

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
  static auto next(KeyCursor& cursor) -> void {
    ++cursor.position;
    ++cursor.entriesRead;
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

auto keyNumbers(std::vector<RankedKey<std::string>> const& entries)
    -> std::vector<std::uint64_t> {
  auto numbers = std::vector<std::uint64_t>{};
  for (auto const& entry : entries) {
    numbers.push_back(std::stoull(entry.key.substr(1)));
  }
  return numbers;
}

// A seeded rank, so that the tests do not depend on the hash of the server:
// FNV-1a over the key, started from the mixed seed and finished with the
// splitmix64 finalizer.
struct TestRank {
  std::uint64_t seed;

  static constexpr auto mix(std::uint64_t value) -> std::uint64_t {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
  }

  auto operator()(std::string_view key) const -> std::uint64_t {
    auto hash = mix(seed);
    for (auto const c : key) {
      hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
    }
    return mix(hash);
  }
};

static_assert(SampleRank<TestRank, std::string_view>);

auto sampleRankedKeys(std::uint64_t seed, std::size_t size, std::uint64_t count)
    -> std::vector<std::uint64_t> {
  auto cursor = makeCursor(size);
  return keyNumbers(sampleBottomK<std::string>(cursor, count, TestRank{seed}));
}

}  // namespace

static_assert(SampleReservoir<VectorReservoir<RankedKey<std::string>>,
                              RankedKey<std::string_view>>);
static_assert(!SampleReservoir<VectorReservoir<RankedKey<int>>,
                               RankedKey<std::string_view>>);
static_assert(std::totally_ordered<RankedKey<std::string>>);
static_assert(std::totally_ordered<RankedKey<int>>);

namespace {
struct UnorderedKey {};
}  // namespace

static_assert(!std::totally_ordered<RankedKey<UnorderedKey>>);

TEST(BottomKTest, count_0_gives_empty_sample) {
  EXPECT_TRUE(sampleRankedKeys(1, 10, 0).empty());
}

TEST(BottomKTest, empty_cursor_gives_empty_sample) {
  EXPECT_TRUE(sampleRankedKeys(1, 0, 10).empty());
}

TEST(BottomKTest, count_at_least_size_takes_all) {
  auto const all = sampleRankedKeys(1, 5, 5);
  auto sorted = all;
  std::ranges::sort(sorted);
  EXPECT_EQ((std::vector<std::uint64_t>{0, 1, 2, 3, 4}), sorted);
  for (auto const count : {6ULL, 1000ULL}) {
    EXPECT_EQ(all, sampleRankedKeys(1, 5, count));
  }
}

TEST(BottomKTest, result_is_sorted_by_rank) {
  auto cursor = makeCursor(1000);
  auto const sample = sampleBottomK<std::string>(cursor, 50, TestRank{3});
  ASSERT_EQ(50U, sample.size());
  for (auto const& entry : sample) {
    EXPECT_EQ(TestRank{3}(entry.key), entry.rank);
  }
  EXPECT_TRUE(std::ranges::is_sorted(sample));
}

TEST(BottomKTest, keeps_the_lowest_ranks) {
  auto cursor = makeCursor(1000);
  auto const sample = sampleBottomK<std::string>(cursor, 20, TestRank{5});
  auto ranks = std::vector<std::uint64_t>{};
  for (std::size_t i = 0; i < 1000; ++i) {
    ranks.push_back(TestRank{5}("k" + std::to_string(i)));
  }
  std::ranges::sort(ranks);
  for (std::size_t i = 0; i < sample.size(); ++i) {
    EXPECT_EQ(ranks[i], sample[i].rank);
  }
}

TEST(BottomKTest, equal_ranks_are_ordered_by_key) {
  auto const a = RankedKey<std::string>{.rank = 1, .key = "a"};
  auto const b = RankedKey<std::string>{.rank = 1, .key = "b"};
  auto const c = RankedKey<std::string>{.rank = 0, .key = "c"};
  EXPECT_LT(a, b);
  EXPECT_LT(c, a);

  auto const low = RankedKey<int>{.rank = 1, .key = 2};
  auto const high = RankedKey<int>{.rank = 1, .key = 10};
  EXPECT_LT(low, high);
}

// With equal ranks, the cursor's std::string_view keys are compared with the
// stored std::string keys, and the lowest keys win.
TEST(BottomKTest, equal_ranks_keep_the_lowest_keys) {
  auto cursor = makeCursor(100);
  auto const sample = sampleBottomK<std::string>(
      cursor, 3, [](std::string_view) { return std::uint64_t{7}; });
  ASSERT_EQ(3U, sample.size());
  EXPECT_EQ("k0", sample[0].key);
  EXPECT_EQ("k1", sample[1].key);
  EXPECT_EQ("k10", sample[2].key);
}

TEST(BottomKTest, sample_is_distinct_and_has_requested_size) {
  for (std::uint64_t seed = 0; seed < 100; ++seed) {
    auto sample = sampleRankedKeys(seed, 60, 50);
    EXPECT_EQ(50U, sample.size());
    std::ranges::sort(sample);
    EXPECT_EQ(sample.end(), std::ranges::adjacent_find(sample));
    EXPECT_LT(sample.back(), 60U);
  }
}

TEST(BottomKTest, reads_every_entry_once) {
  auto cursor = makeCursor(1000);
  sampleBottomK<std::string>(cursor, 10, TestRank{3});
  EXPECT_EQ(1000U, cursor.entriesRead);
}

TEST(BottomKTest, every_prefix_is_a_smaller_sample) {
  auto const large = sampleRankedKeys(9, 1000, 50);
  auto const small = sampleRankedKeys(9, 1000, 10);
  EXPECT_TRUE(std::ranges::equal(small, std::span{large}.first(10)));
}

TEST(BottomKTest, order_of_entries_does_not_matter) {
  auto forward = makeCursor(500);
  auto backward = makeCursor(500);
  std::ranges::reverse(backward.keys);
  EXPECT_EQ(keyNumbers(sampleBottomK<std::string>(forward, 20, TestRank{4})),
            keyNumbers(sampleBottomK<std::string>(backward, 20, TestRank{4})));
}

namespace {

// Splits keys k0..k(n-1) into consecutive parts of the given sizes and returns
// the bottom-k sample of each part as a cursor, the way shards answer.
auto makePartSamples(std::vector<std::size_t> const& sizes, std::uint64_t seed,
                     std::uint64_t count) -> std::vector<KeyCursor> {
  auto parts = std::vector<KeyCursor>{};
  auto first = std::size_t{0};
  for (auto const size : sizes) {
    auto part = makeCursor(first + size);
    part.keys.erase(part.keys.begin(), part.keys.begin() + first);
    auto sample = KeyCursor{};
    for (auto& entry :
         sampleBottomK<std::string>(part, count, TestRank{seed})) {
      sample.keys.push_back(std::move(entry.key));
    }
    parts.push_back(std::move(sample));
    first += size;
  }
  return parts;
}

auto mergeKeys(std::vector<KeyCursor>& parts, std::uint64_t seed,
               std::uint64_t count) -> std::vector<std::string> {
  auto merged = std::vector<std::string>{};
  mergeBottomK(std::span{parts}, TestRank{seed}, count,
               [&merged](std::string_view key) { merged.emplace_back(key); });
  return merged;
}

}  // namespace

// The coordinator merges the bottom-k samples of the shards. That must give
// the sample of the whole collection, whatever the shard sizes are.
TEST(MergeBottomKTest, samples_of_parts_give_sample_of_whole) {
  for (auto const& sizes :
       {std::vector<std::size_t>{300}, std::vector<std::size_t>{100, 100, 100},
        std::vector<std::size_t>{5, 0, 290, 5}}) {
    auto parts = makePartSamples(sizes, 8, 25);
    EXPECT_EQ(sampleRankedKeys(8, 300, 25),
              keyNumbers(mergeKeys(parts, 8, 25)));
  }
}

TEST(MergeBottomKTest, count_above_total_takes_every_key) {
  auto parts = makePartSamples({3, 4}, 2, 10);
  EXPECT_EQ(sampleRankedKeys(2, 7, 10), keyNumbers(mergeKeys(parts, 2, 10)));
}

TEST(MergeBottomKTest, count_0_and_no_parts_give_empty_sample) {
  auto parts = makePartSamples({10, 10}, 1, 5);
  EXPECT_TRUE(mergeKeys(parts, 1, 0).empty());
  auto none = std::vector<KeyCursor>{};
  EXPECT_TRUE(mergeKeys(none, 1, 5).empty());
}

TEST(MergeBottomKTest, equal_ranks_are_merged_by_key) {
  auto parts = std::vector<KeyCursor>{KeyCursor{.keys = {"a", "c"}},
                                      KeyCursor{.keys = {"b", "d"}}};
  auto merged = std::vector<std::string>{};
  mergeBottomK(
      std::span{parts}, [](std::string_view) { return std::uint64_t{7}; }, 3,
      [&merged](std::string_view key) { merged.emplace_back(key); });
  EXPECT_EQ((std::vector<std::string>{"a", "b", "c"}), merged);
}

TEST(MergeBottomKTest, reads_only_the_taken_keys) {
  auto parts = makePartSamples({100, 100, 100}, 4, 50);
  mergeKeys(parts, 4, 10);
  auto read = std::uint64_t{0};
  for (auto const& part : parts) {
    read += part.entriesRead;
  }
  EXPECT_EQ(10U, read);
}

TEST(BottomKTest, different_seeds_give_different_samples) {
  EXPECT_NE(sampleRankedKeys(1, 1000, 10), sampleRankedKeys(2, 1000, 10));
}

TEST(BottomKTest, every_entry_is_equally_likely) {
  constexpr auto size = std::size_t{30};
  constexpr auto trials = std::uint64_t{30000};
  auto picks = std::vector<int>(size, 0);
  for (std::uint64_t seed = 0; seed < trials; ++seed) {
    for (auto const key : sampleRankedKeys(seed, size, 3)) {
      ++picks[key];
    }
  }
  // Expected 3000 per entry, standard deviation about 52.
  for (auto const pickCount : picks) {
    EXPECT_NEAR(3000, pickCount, 300);
  }
}

TEST(BottomKTest, every_pair_is_equally_likely) {
  constexpr auto size = std::size_t{6};
  constexpr auto trials = std::uint64_t{30000};
  auto pairs = std::vector<int>(size * size, 0);
  for (std::uint64_t seed = 0; seed < trials; ++seed) {
    auto sample = sampleRankedKeys(seed, size, 2);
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

// The result is not shuffled, so the rank order itself must be uniform.
TEST(BottomKTest, first_entry_is_equally_likely) {
  constexpr auto size = std::size_t{10};
  constexpr auto trials = std::uint64_t{20000};
  auto firsts = std::vector<int>(size, 0);
  for (std::uint64_t seed = 0; seed < trials; ++seed) {
    ++firsts[sampleRankedKeys(seed, size, size).front()];
  }
  // Expected 2000 per entry, standard deviation about 42.
  for (auto const firstCount : firsts) {
    EXPECT_NEAR(2000, firstCount, 300);
  }
}
