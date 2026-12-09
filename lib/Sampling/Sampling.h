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

#include <algorithm>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace arangodb::sampling {

// Sampling uses std::mt19937_64 seeded with the request's 64-bit seed. The C++
// standard specifies its output sequence exactly. The standard distributions,
// such as std::uniform_int_distribution, are implementation-defined and differ
// between libstdc++ and libc++, so they must not be used here.
using SampleGenerator = std::mt19937_64;

// Returns a value in [0, bound) with exactly equal probabilities, using
// Lemire's multiply-and-reject method ("Fast Random Integer Generation in an
// Interval", 2019). A plain `rng() % bound` would prefer small values.
// Precondition: bound > 0.
inline auto calcUniformBelow(SampleGenerator& rng, std::uint64_t bound)
    -> std::uint64_t {
  __extension__ using Uint128 = unsigned __int128;
  constexpr auto lowBits = 64;

  auto product = Uint128{rng()} * bound;
  auto low = static_cast<std::uint64_t>(product);
  if (low < bound) {
    // 2^64 mod bound: the number of low values that would make some results
    // more likely than others. Draws that land there are repeated.
    auto const threshold = (0 - bound) % bound;
    while (low < threshold) {
      product = Uint128{rng()} * bound;
      low = static_cast<std::uint64_t>(product);
    }
  }
  return static_cast<std::uint64_t>(product >> lowBits);
}

// Maps 64 random bits to a value in the open interval (0, 1). It uses the top
// 52 bits and centers the value in its bucket, so that neither 0 nor 1 can
// occur. Algorithm L takes the logarithm of this value and would fail on 0.
// With 53 bits, the top bucket center 1 - 2^-54 is not a double and rounds
// to 1.
constexpr auto calcOpenUnitFromBits(std::uint64_t bits) -> double {
  constexpr auto usedBits = 52;
  constexpr auto unusedBits = 64 - usedBits;
  constexpr auto bucketWidth = 0x1p-52;
  return (static_cast<double>(bits >> unusedBits) + 0.5) * bucketWidth;
}

inline auto calcUniformOpenUnit(SampleGenerator& rng) -> double {
  return calcOpenUnitFromBits(rng());
}

// Access to a forward-only cursor over the entries to sample, for example an
// iterator over the primary index. Specialize this for a new cursor type.
//
// Required members:
//   using value_type = ...;
//   static auto hasEntry(Cursor const&) -> bool;
//   static auto current(Cursor const&) -> value_type;
//   static auto skip(Cursor&, std::uint64_t count) -> void;
//
// `skip` moves forward by `count` entries, or to the end if fewer are left.
// `count` can be 0 and can be far larger than the number of entries.
// `current` may return a view into the cursor, such as a std::string_view of
// the index key. Such a value is only valid until the next `skip`.
template<typename Cursor>
struct SampleCursorTraits;

template<typename Cursor>
concept SampleCursor =
    requires(Cursor& cursor, Cursor const& constCursor, std::uint64_t count) {
      typename SampleCursorTraits<Cursor>::value_type;
      {
        SampleCursorTraits<Cursor>::hasEntry(constCursor)
      } -> std::same_as<bool>;
      {
        SampleCursorTraits<Cursor>::current(constCursor)
      } -> std::convertible_to<typename SampleCursorTraits<Cursor>::value_type>;
      { SampleCursorTraits<Cursor>::skip(cursor, count) } -> std::same_as<void>;
    };

template<SampleCursor Cursor>
using SampleCursorValue = typename SampleCursorTraits<Cursor>::value_type;

// Algorithm L needs the k-th root of a uniform value in (0, 1) for the
// threshold `w`, and a geometric skip length for a given `w`.
inline auto calcThresholdFactor(SampleGenerator& rng, double count) -> double {
  return std::exp(std::log(calcUniformOpenUnit(rng)) / count);
}

// Returns the number of entries to skip before the next entry that enters the
// reservoir, or nothing if the skip is longer than any collection can be.
// The comparison is written so that NaN also counts as "too long".
inline auto calcSkipLength(SampleGenerator& rng, double threshold)
    -> std::optional<std::uint64_t> {
  constexpr auto maxSkipLength = 0x1p63;
  auto const length =
      std::floor(std::log(calcUniformOpenUnit(rng)) / std::log1p(-threshold));
  if (!(length < maxSkipLength)) {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(length);
}

// Storage for the entries of a sample: one slot per requested entry,
// allocated before sampling starts and never moved. `slots` returns all of
// them as a contiguous range, and `assign` stores a value in the slot at
// `index`. A stored entry can own what the value only views, such as a
// std::string for a std::string_view.
template<typename Reservoir, typename Value>
concept SampleReservoir =
    requires(Reservoir& reservoir, Value value, std::size_t index) {
      std::span{reservoir.slots()};
      reservoir.assign(index, value);
    };

// Fills the first min(number of slots, number of entries) slots of the
// reservoir with entries of the cursor and returns how many it filled. Every
// subset of that size has the same probability. The order of
// the entries depends on the draws and is not the cursor order.
//
// Uses Algorithm L (Kim-Hung Li, "Reservoir-Sampling Algorithms of Time
// Complexity O(n(1 + log(N/n)))", ACM TOMS 1994). It reads every entry once
// but draws random numbers only for the entries that enter the reservoir,
// which is O(count * log(N / count)) draws for N entries.
//
// The skip lengths are computed with std::log, std::exp and std::log1p. Their
// results are not specified to the last bit, so the sample for a seed is only
// guaranteed to be the same for the same build.
//
// Precondition: the cursor is on its first entry.
template<SampleCursor Cursor,
         SampleReservoir<SampleCursorValue<Cursor>> Reservoir>
auto fillReservoir(SampleGenerator& rng, Cursor& cursor, Reservoir& reservoir)
    -> std::size_t {
  using Traits = SampleCursorTraits<Cursor>;
  auto const count = std::span{reservoir.slots()}.size();
  auto filled = std::size_t{0};
  for (; filled < count && Traits::hasEntry(cursor); ++filled) {
    reservoir.assign(filled, Traits::current(cursor));
    Traits::skip(cursor, 1);
  }
  auto const k = static_cast<double>(count);
  auto threshold = calcThresholdFactor(rng, k);
  while (true) {
    auto const skipLength = calcSkipLength(rng, threshold);
    if (!skipLength.has_value()) {
      break;
    }
    Traits::skip(cursor, *skipLength);
    if (!Traits::hasEntry(cursor)) {
      break;
    }
    reservoir.assign(calcUniformBelow(rng, count), Traits::current(cursor));
    Traits::skip(cursor, 1);
    threshold *= calcThresholdFactor(rng, k);
  }
  return filled;
}

// A reservoir in a std::vector, for samples whose memory is not tracked.
template<typename Stored>
struct VectorReservoir {
  explicit VectorReservoir(std::size_t count) : stored(count) {}

  std::vector<Stored> stored;

  auto slots() noexcept -> std::span<Stored> { return stored; }
  template<typename Value>
    requires std::constructible_from<Stored, Value const&>
  auto assign(std::size_t index, Value const& value) -> void {
    stored[index] = Stored(value);
  }
};

// fillReservoir with a std::vector of `count` slots.
template<typename Stored, SampleCursor Cursor>
  requires std::constructible_from<Stored, SampleCursorValue<Cursor> const&>
auto sampleReservoir(SampleGenerator& rng, Cursor& cursor, std::uint64_t count)
    -> std::vector<Stored> {
  auto reservoir = VectorReservoir<Stored>{count};
  reservoir.stored.resize(fillReservoir(rng, cursor, reservoir));
  return std::move(reservoir.stored);
}

// Puts the entries in a random order in which every permutation has the same
// probability (Fisher-Yates). Every prefix of a shuffled uniform sample is
// then also a uniform sample. std::shuffle is not used because its draws are
// implementation-defined via uniform_int_distribution.
template<typename Entry>
auto shuffle(SampleGenerator& rng, std::span<Entry> entries) -> void {
  for (auto size = entries.size(); size > 1; --size) {
    auto const other = calcUniformBelow(rng, size);
    std::swap(entries[size - 1], entries[other]);
  }
}

// Bottom-k sampling (Cohen and Kaplan, "Summarizing Data using Bottom-k
// Sketches", PODC 2007) gives every key a rank and keeps the `count` keys with
// the lowest ranks. With a rank that is a seeded hash of the key, the sample
// depends only on the seed and the set of keys: not on their order and not on
// how they are split over shards. The union of the bottom-k samples of the
// shards then contains the bottom-k sample of the whole collection.
template<typename Rank, typename Key>
concept SampleRank =
    std::regular_invocable<Rank const&, Key> &&
    std::same_as<std::invoke_result_t<Rank const&, Key>, std::uint64_t>;

// Ordered by rank. Equal ranks are ordered by key, so that the sample stays a
// function of the ranks and the set of keys.
template<typename Key>
struct RankedKey {
  std::uint64_t rank;
  Key key;

  friend auto operator<=>(RankedKey const&, RankedKey const&) = default;

  // The same rank with another key type, such as an owned std::string for a
  // std::string_view.
  template<typename Other>
    requires std::constructible_from<Other, Key const&>
  explicit operator RankedKey<Other>() const {
    return {rank, Other(key)};
  }
};

// Fills the first min(number of slots, number of keys) slots of the
// reservoir with the keys of the cursor that have the lowest ranks, sorted by
// rank, and returns how many it filled. Every prefix of the result is the
// bottom-k sample of its own size. It ranks every key once. The reservoir
// receives RankedKey values, which this keeps in heap order in the slots.
//
// Precondition: the cursor is on its first entry.
template<SampleCursor Cursor, SampleRank<SampleCursorValue<Cursor>> Rank,
         SampleReservoir<RankedKey<SampleCursorValue<Cursor>>> Reservoir>
auto fillBottomK(Cursor& cursor, Rank const& rank, Reservoir& reservoir)
    -> std::size_t {
  using Traits = SampleCursorTraits<Cursor>;
  auto const slots = std::span{reservoir.slots()};
  auto filled = std::size_t{0};
  if (slots.empty()) {
    return filled;
  }
  for (; Traits::hasEntry(cursor); Traits::skip(cursor, 1)) {
    auto const key = Traits::current(cursor);
    auto const candidate =
        RankedKey<SampleCursorValue<Cursor>>{.rank = rank(key), .key = key};
    if (filled < slots.size()) {
      reservoir.assign(filled, candidate);
      std::ranges::push_heap(slots.first(++filled));
      continue;
    }
    // The cursor's key and the stored one can have different types, such as
    // std::string_view and std::string, so this compares them as tuples in
    // the order of RankedKey.
    auto const& top = slots.front();
    if (std::tie(candidate.rank, candidate.key) < std::tie(top.rank, top.key)) {
      std::ranges::pop_heap(slots);
      reservoir.assign(slots.size() - 1, candidate);
      std::ranges::push_heap(slots);
    }
  }
  std::ranges::sort_heap(slots.first(filled));
  return filled;
}

// fillBottomK with a std::vector of `count` slots.
template<typename Stored, SampleCursor Cursor,
         SampleRank<SampleCursorValue<Cursor>> Rank>
auto sampleBottomK(Cursor& cursor, std::uint64_t count, Rank const& rank)
    -> std::vector<RankedKey<Stored>> {
  auto reservoir = VectorReservoir<RankedKey<Stored>>{count};
  reservoir.stored.resize(fillBottomK(cursor, rank, reservoir));
  return std::move(reservoir.stored);
}

// Splits a sample of `count` documents over the shards. Shard i then samples
// `result[i]` documents from its own data, independently of the other shards.
//
// The split draws documents one at a time, without replacement, from all
// documents that are not drawn yet, and counts the shard of each. This gives
// each shard the share that a uniform sample over the whole collection would
// contain. For a given share, the documents of a shard in a uniform sample are
// a uniform subset of that shard, so independent per-shard sampling keeps the
// result uniform. It needs one draw and O(number of shards) steps per
// document.
inline auto splitSampleCount(SampleGenerator& rng, std::uint64_t count,
                             std::span<std::uint64_t const> shardSizes)
    -> std::vector<std::uint64_t> {
  auto counts = std::vector<std::uint64_t>(shardSizes.size(), 0);
  auto left = std::uint64_t{0};
  for (auto const size : shardSizes) {
    left += size;
  }

  for (count = std::min(count, left); count > 0; --count, --left) {
    auto position = calcUniformBelow(rng, left);
    auto shard = std::size_t{0};
    while (position >= shardSizes[shard] - counts[shard]) {
      position -= shardSizes[shard] - counts[shard];
      ++shard;
    }
    ++counts[shard];
  }
  return counts;
}

}  // namespace arangodb::sampling
