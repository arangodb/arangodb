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
#include "Basics/debugging.h"
#include "Basics/voc-errors.h"
#include "Metrics/Counter.h"
#include "Metrics/Gauge.h"

#include <limits>

namespace arangodb {
namespace {

auto roundUpToChunks(std::uint64_t bytes) -> std::uint64_t {
  auto constexpr chunk = CollectionSampleMemory::kChunkSize;
  return (bytes + chunk - 1) / chunk * chunk;
}

}  // namespace

CollectionSampleMemoryBudget::CollectionSampleMemoryBudget(
    std::uint64_t limit, metrics::Gauge<std::uint64_t>& usage,
    metrics::Counter& limitReached) noexcept
    : _limit(limit == 0 ? std::numeric_limits<std::uint64_t>::max() : limit),
      _usage(usage),
      _limitReached(limitReached) {}

auto CollectionSampleMemoryBudget::tryReserve(std::uint64_t bytes) noexcept
    -> bool {
  auto expected = _usage.load();
  while (expected <= _limit && bytes <= _limit - expected) {
    if (_usage.compare_exchange_weak(expected, expected + bytes)) {
      return true;
    }
  }
  _limitReached.count();
  return false;
}

auto CollectionSampleMemoryBudget::release(std::uint64_t bytes) noexcept
    -> void {
  TRI_ASSERT(_usage.load() >= bytes);
  _usage.fetch_sub(bytes);
}

CollectionSampleMemory::CollectionSampleMemory(
    CollectionSampleMemoryBudget& budget) noexcept
    : _budget(budget) {}

CollectionSampleMemory::~CollectionSampleMemory() {
  _budget.release(_reserved);
}

auto CollectionSampleMemory::increase(std::uint64_t bytes) -> void {
  auto const used = _used + bytes;
  if (used > _reserved) {
    auto const missing = roundUpToChunks(used - _reserved);
    if (!_budget.tryReserve(missing)) {
      THROW_ARANGO_EXCEPTION_MESSAGE(
          TRI_ERROR_RESOURCE_LIMIT,
          "not enough memory for collection samples on this server; retry "
          "later or use a smaller count. The limit for all sample requests "
          "together is set with --collection-sample.max-memory-usage");
    }
    _reserved += missing;
  }
  _used = used;
}

auto CollectionSampleMemory::decrease(std::uint64_t bytes) noexcept -> void {
  TRI_ASSERT(_used >= bytes);
  _used -= bytes;
  // Keeping one spare chunk avoids releasing and reserving the same chunk
  // again when the usage goes up and down around a chunk boundary.
  auto const keep = roundUpToChunks(_used) + kChunkSize;
  if (_reserved > keep) {
    _budget.release(_reserved - keep);
    _reserved = keep;
  }
}

}  // namespace arangodb
