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

#include "Metrics/Fwd.h"

#include <cstdint>

namespace arangodb {

// The memory budget that all sample requests on a server share. The reserved
// amount is kept in the usage gauge itself, so the metric always shows the
// exact reservation.
class CollectionSampleMemoryBudget {
 public:
  // A limit of 0 means no limit.
  CollectionSampleMemoryBudget(std::uint64_t limit,
                               metrics::Gauge<std::uint64_t>& usage,
                               metrics::Counter& limitReached) noexcept;

  // Returns false, and counts it in limitReached, if the reservation would
  // exceed the limit.
  [[nodiscard]] auto tryReserve(std::uint64_t bytes) noexcept -> bool;
  auto release(std::uint64_t bytes) noexcept -> void;

 private:
  std::uint64_t _limit;
  metrics::Gauge<std::uint64_t>& _usage;
  metrics::Counter& _limitReached;
};

// Tracks the memory of one sample request. It reserves from the budget in
// chunks, so that most small allocations do not touch the shared counter.
// The destructor releases everything that is still reserved, so memory that
// a request keeps until it ends needs no matching decrease.
// Not thread-safe: a request uses it from one thread at a time.
class CollectionSampleMemory {
 public:
  static constexpr std::uint64_t kChunkSize = 256 * 1024;

  explicit CollectionSampleMemory(
      CollectionSampleMemoryBudget& budget) noexcept;
  ~CollectionSampleMemory();
  CollectionSampleMemory(CollectionSampleMemory const&) = delete;
  auto operator=(CollectionSampleMemory const&)
      -> CollectionSampleMemory& = delete;

  // Throws TRI_ERROR_RESOURCE_LIMIT if the budget cannot cover the increase.
  auto increase(std::uint64_t bytes) -> void;
  auto decrease(std::uint64_t bytes) noexcept -> void;

  auto used() const noexcept -> std::uint64_t { return _used; }
  auto reserved() const noexcept -> std::uint64_t { return _reserved; }

 private:
  CollectionSampleMemoryBudget& _budget;
  std::uint64_t _used = 0;
  std::uint64_t _reserved = 0;
};

// Tracks memory for the lifetime of the scope, for data that a request frees
// before it ends.
class CollectionSampleMemoryScope {
 public:
  explicit CollectionSampleMemoryScope(CollectionSampleMemory& memory) noexcept
      : _memory(memory) {}
  CollectionSampleMemoryScope(CollectionSampleMemory& memory,
                              std::uint64_t bytes)
      : _memory(memory) {
    increase(bytes);
  }
  ~CollectionSampleMemoryScope() { _memory.decrease(_tracked); }
  CollectionSampleMemoryScope(CollectionSampleMemoryScope const&) = delete;
  auto operator=(CollectionSampleMemoryScope const&)
      -> CollectionSampleMemoryScope& = delete;

  auto increase(std::uint64_t bytes) -> void {
    _memory.increase(bytes);
    _tracked += bytes;
  }
  auto decrease(std::uint64_t bytes) noexcept -> void {
    _memory.decrease(bytes);
    _tracked -= bytes;
  }

 private:
  CollectionSampleMemory& _memory;
  std::uint64_t _tracked = 0;
};

}  // namespace arangodb
