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
#include "RocksDBEngine/RocksDBCollectionSample.h"

#include "Basics/Exceptions.h"
#include "Basics/RocksDBUtils.h"
#include "Basics/debugging.h"

#include "RocksDBEngine/RocksDBCollection.h"
#include "RocksDBEngine/RocksDBCommon.h"
#include "RocksDBEngine/RocksDBKey.h"
#include "RocksDBEngine/RocksDBKeyBounds.h"
#include "RocksDBEngine/RocksDBPrimaryIndex.h"
#include "RocksDBEngine/RocksDBTransactionMethods.h"
#include "RocksDBEngine/RocksDBTransactionState.h"
#include "Sampling/Sampling.h"
#include "Transaction/Methods.h"
#include "VocBase/CollectionSampleMemory.h"
#include "VocBase/LogicalCollection.h"

#include <rocksdb/iterator.h>
#include <rocksdb/status.h>
#include <velocypack/Builder.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace arangodb {
namespace {

class PrimaryKeyCursor {
 public:
  PrimaryKeyCursor(transaction::Methods& trx,
                   LogicalCollection const& collection)
      : PrimaryKeyCursor(
            trx, collection.id(),
            *toRocksDBCollection(collection.getPhysical())->primaryIndex()) {}

  // rocksdb keeps a pointer to _upper, so PrimaryKeyCursor has to have a stable
  // address.
  PrimaryKeyCursor(PrimaryKeyCursor const&) = delete;
  auto operator=(PrimaryKeyCursor const&) -> PrimaryKeyCursor& = delete;

  auto hasEntry() const -> bool { return _iterator->Valid(); }
  auto key() const -> std::string_view {
    return RocksDBKey::primaryKey(_iterator->key());
  }
  auto next() -> void {
    _iterator->Next();
    ++_scannedEntries;
  }
  auto scannedEntries() const -> std::uint64_t { return _scannedEntries; }

  auto throwOnError() const -> void {
    TRI_IF_FAILURE("CollectionSample::scanFails") {
      THROW_ARANGO_EXCEPTION(rocksutils::convertStatus(
          rocksdb::Status::Corruption("simulated checksum mismatch in "
                                      "/tmp/engine-rocksdb/000123.sst")));
    }
    rocksutils::checkIteratorStatus(*_iterator);
  }

 private:
  PrimaryKeyCursor(transaction::Methods& trx, DataSourceId collectionId,
                   RocksDBPrimaryIndex const& index)
      : _bounds(RocksDBKeyBounds::PrimaryIndex(index.objectId())),
        _upperBound(_bounds.end()) {
    auto* methods = RocksDBTransactionState::toMethods(&trx, collectionId);
    _iterator = methods->NewIterator(
        index.columnFamily(), [this](ReadOptions& options) {
          options.iterate_upper_bound = &_upperBound;
          options.fill_cache = false;  // do not pollute the cache
        });
    _iterator->Seek(_bounds.start());
  }

  // _upperBound points into the buffer of _bounds.
  RocksDBKeyBounds _bounds;
  rocksdb::Slice _upperBound;
  std::unique_ptr<rocksdb::Iterator> _iterator;
  std::uint64_t _scannedEntries = 0;
};

using RankedKey = sampling::RankedKey<std::string>;

// The count can be any 64-bit value. Capping the slots keeps the size from
// wrapping around to a small value that the memory budget would accept.
auto calcSlotBytes(std::uint64_t count) -> std::uint64_t {
  constexpr auto kMaxSlots =
      std::uint64_t{std::numeric_limits<std::int64_t>::max()} /
      sizeof(RankedKey);
  return std::min(count, kMaxSlots) * sizeof(RankedKey);
}

class KeyReservoir {
 public:
  KeyReservoir(CollectionSampleMemory& memory, std::uint64_t count)
      : _memory(memory, calcSlotBytes(count)), _slots(count) {}

  auto slots() noexcept -> std::span<RankedKey> { return _slots; }
  auto assign(std::size_t index,
              sampling::RankedKey<std::string_view> const& value) -> void {
    _memory.increase(value.key.size());
    _memory.decrease(_slots[index].key.size());
    _slots[index] = RankedKey(value);
  }

 private:
  CollectionSampleMemoryScope _memory;
  std::vector<RankedKey> _slots;
};

}  // namespace

template<>
struct sampling::SampleCursorTraits<PrimaryKeyCursor> {
  using value_type = std::string_view;

  static auto hasEntry(PrimaryKeyCursor const& cursor) -> bool {
    return cursor.hasEntry();
  }
  static auto current(PrimaryKeyCursor const& cursor) -> std::string_view {
    return cursor.key();
  }
  static auto next(PrimaryKeyCursor& cursor) -> void { cursor.next(); }
};

namespace {

template<std::ranges::input_range Keys>
auto calcArraySize(Keys const& keys) -> std::uint64_t {
  auto size = std::uint64_t{0};
  for (auto const& key : keys) {
    size += key.size() + (key.size() <= 126 ? 1 : 9);
  }
  return size;
}

template<typename Keys>
auto buildKeyArray(Keys const& keys) -> velocypack::Builder {
  auto array = velocypack::Builder{};
  // use unindexed array, we don't do random access on the result
  array.openArray(true);
  for (auto const& key : keys) {
    array.add(velocypack::Value(key));
  }
  array.close();
  return array;
}

auto sampleKeysByRank(transaction::Methods& trx,
                      LogicalCollection const& collection, std::uint64_t seed,
                      std::uint64_t count, CollectionSampleMemory& memory,
                      CollectionSampleMetricsRecord& metrics) -> VPackString {
  auto cursor = PrimaryKeyCursor{trx, collection};
  auto reservoir = KeyReservoir{memory, count};
  auto const filled = sampling::fillBottomK(
      cursor,
      [seed](std::string_view key) {
        return calcCollectionSampleRank(seed, key);
      },
      reservoir);
  cursor.throwOnError();

  auto const keys =
      reservoir.slots().first(filled) | std::views::transform(&RankedKey::key);
  auto builderMemory = CollectionSampleMemoryScope{memory};
  builderMemory.increase(calcArraySize(keys));
  auto const entries = buildKeyArray(keys);
  // The returned copy stays tracked until the request ends.
  memory.increase(entries.size());
  metrics.scannedEntries += cursor.scannedEntries();
  return VPackString{entries.slice()};
}

}  // namespace

auto sampleCollection(transaction::Methods& trx,
                      LogicalCollection const& collection,
                      CollectionSampleOptions const& options,
                      CollectionSampleMemory& memory,
                      CollectionSampleMetricsRecord& metrics) -> VPackString {
  switch (options.format) {
    case CollectionSampleFormat::kKeys:
      return sampleKeysByRank(trx, collection, options.seed, options.count,
                              memory, metrics);
  }
  ADB_UNREACHABLE;
}

}  // namespace arangodb
