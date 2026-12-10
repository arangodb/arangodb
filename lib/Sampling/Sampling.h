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
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace arangodb::sampling {

// Access to a forward-only cursor over the entries to sample, for example an
// iterator over the primary index. Specialize this for a new cursor type.
//
// Required members:
//   using value_type = ...;
//   static auto hasEntry(Cursor const&) -> bool;
//   static auto current(Cursor const&) -> value_type;
//   static auto next(Cursor&) -> void;
//
// `current` and `next` are only called while `hasEntry` is true. `current`
// may return a view into the cursor, such as a std::string_view of the index
// key. Such a value is only valid until the next `next`.
template<typename Cursor>
struct SampleCursorTraits;

template<typename Cursor>
concept SampleCursor = requires(Cursor& cursor, Cursor const& constCursor) {
  typename SampleCursorTraits<Cursor>::value_type;
  { SampleCursorTraits<Cursor>::hasEntry(constCursor) } -> std::same_as<bool>;
  {
    SampleCursorTraits<Cursor>::current(constCursor)
  } -> std::convertible_to<typename SampleCursorTraits<Cursor>::value_type>;
  { SampleCursorTraits<Cursor>::next(cursor) } -> std::same_as<void>;
};

template<SampleCursor Cursor>
using SampleCursorValue = typename SampleCursorTraits<Cursor>::value_type;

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
  for (; Traits::hasEntry(cursor); Traits::next(cursor)) {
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

// Merges bottom-k samples of disjoint parts, such as the shards of a
// collection, into the bottom-k sample of their union and calls `emit` with
// its first `count` keys in rank order. A key is ranked only when it reaches
// the front of its cursor, so this ranks about count + cursors.size() keys
// instead of all keys of all cursors.
//
// Precondition: every cursor is on its first entry and yields its keys sorted
// by rank, as fillBottomK returns them.
template<SampleCursor Cursor, SampleRank<SampleCursorValue<Cursor>> Rank,
         std::invocable<SampleCursorValue<Cursor>> Emit>
auto mergeBottomK(std::span<Cursor> cursors, Rank const& rank,
                  std::uint64_t count, Emit&& emit) -> void {
  using Traits = SampleCursorTraits<Cursor>;
  struct Front {
    RankedKey<SampleCursorValue<Cursor>> entry;
    std::size_t cursor;
  };
  auto const rankFront = [&](std::size_t index) {
    auto const key = Traits::current(cursors[index]);
    return Front{.entry = {.rank = rank(key), .key = key}, .cursor = index};
  };
  auto const isLater = [](Front const& lhs, Front const& rhs) {
    return lhs.entry > rhs.entry;
  };

  auto fronts = std::vector<Front>{};
  fronts.reserve(cursors.size());
  for (std::size_t index = 0; index < cursors.size(); ++index) {
    if (Traits::hasEntry(cursors[index])) {
      fronts.push_back(rankFront(index));
    }
  }
  std::ranges::make_heap(fronts, isLater);

  for (auto taken = std::uint64_t{0}; taken < count && !fronts.empty();
       ++taken) {
    std::ranges::pop_heap(fronts, isLater);
    auto& front = fronts.back();
    emit(front.entry.key);
    auto& cursor = cursors[front.cursor];
    Traits::next(cursor);
    if (Traits::hasEntry(cursor)) {
      front = rankFront(front.cursor);
      std::ranges::push_heap(fronts, isLater);
    } else {
      fronts.pop_back();
    }
  }
}

}  // namespace arangodb::sampling
