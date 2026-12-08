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
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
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

// Storage for the entries of a reservoir sample. `replace` overwrites the
// entry at `index`, which is lower than `size()`.
template<typename Reservoir, typename Value>
concept SampleReservoir =
    requires(Reservoir& reservoir, Value value, std::size_t index) {
      { reservoir.size() } -> std::convertible_to<std::size_t>;
      reservoir.push_back(value);
      reservoir.replace(index, value);
    };

// Fills an empty reservoir with min(count, number of entries) entries of the
// cursor. Every subset of that size has the same probability. The order of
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
auto fillReservoir(SampleGenerator& rng, Cursor& cursor, std::uint64_t count,
                   Reservoir& reservoir) -> void {
  using Traits = SampleCursorTraits<Cursor>;
  while (reservoir.size() < count && Traits::hasEntry(cursor)) {
    reservoir.push_back(Traits::current(cursor));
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
    reservoir.replace(calcUniformBelow(rng, count), Traits::current(cursor));
    Traits::skip(cursor, 1);
    threshold *= calcThresholdFactor(rng, k);
  }
}

// A reservoir in a std::vector. A replaced entry is assigned over the old
// one, so a std::string slot keeps its buffer when the new value fits.
template<typename Stored>
struct VectorReservoir {
  std::vector<Stored> entries;

  auto size() const noexcept -> std::size_t { return entries.size(); }
  template<typename Value>
  auto push_back(Value&& value) -> void {
    entries.emplace_back(std::forward<Value>(value));
  }
  template<typename Value>
  auto replace(std::size_t index, Value&& value) -> void {
    entries[index] = std::forward<Value>(value);
  }
};

// fillReservoir with a std::vector that reserves `count` slots up front.
template<typename Stored, SampleCursor Cursor>
  requires std::constructible_from<Stored, SampleCursorValue<Cursor>> &&
           std::assignable_from<Stored&, SampleCursorValue<Cursor>>
auto sampleReservoir(SampleGenerator& rng, Cursor& cursor, std::uint64_t count)
    -> std::vector<Stored> {
  auto reservoir = VectorReservoir<Stored>{};
  reservoir.entries.reserve(count);
  fillReservoir(rng, cursor, count, reservoir);
  return std::move(reservoir.entries);
}

// Puts the entries in a random order in which every permutation has the same
// probability (Fisher-Yates). Every prefix of a shuffled uniform sample is
// then also a uniform sample. std::shuffle is not used because its draws are
// implementation-defined.
template<typename Entry>
auto shuffle(SampleGenerator& rng, std::span<Entry> entries) -> void {
  for (auto size = entries.size(); size > 1; --size) {
    auto const other = calcUniformBelow(rng, size);
    std::swap(entries[size - 1], entries[other]);
  }
}

struct ShardSample {
  std::uint64_t count = 0;
  std::uint64_t seed = 0;

  friend auto operator==(ShardSample const&, ShardSample const&)
      -> bool = default;
};

// Splits a sample of `count` documents over the shards. Shard i then samples
// `plan[i].count` documents from its own data with `plan[i].seed`,
// independently of the other shards.
//
// The split draws documents one at a time, without replacement, from all
// documents that are not drawn yet, and counts the shard of each. This gives
// each shard the share that a uniform sample over the whole collection would
// contain. For a given share, the documents of a shard in a uniform sample are
// a uniform subset of that shard, so independent per-shard sampling keeps the
// result uniform. It needs one draw and O(number of shards) steps per
// document.
//
// One seed is drawn per shard, in shard order, after the split, also for
// shards with a count of 0. This keeps the seed of a shard independent of
// which other shards are empty.
inline auto planShardSamples(SampleGenerator& rng, std::uint64_t count,
                             std::span<std::uint64_t const> shardSizes)
    -> std::vector<ShardSample> {
  auto plan = std::vector<ShardSample>(shardSizes.size());
  auto left = std::uint64_t{0};
  for (auto const size : shardSizes) {
    left += size;
  }

  for (count = std::min(count, left); count > 0; --count, --left) {
    auto position = calcUniformBelow(rng, left);
    auto shard = std::size_t{0};
    while (position >= shardSizes[shard] - plan[shard].count) {
      position -= shardSizes[shard] - plan[shard].count;
      ++shard;
    }
    ++plan[shard].count;
  }

  for (auto& shard : plan) {
    shard.seed = rng();
  }
  return plan;
}

}  // namespace arangodb::sampling
