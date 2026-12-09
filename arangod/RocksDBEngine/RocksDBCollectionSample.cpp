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

#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace arangodb {
namespace {

// Forward cursor over the _key values in the primary index of one collection.
class PrimaryKeyCursor {
 public:
  PrimaryKeyCursor(transaction::Methods& trx,
                   LogicalCollection const& collection)
      : PrimaryKeyCursor(
            trx, collection.id(),
            *toRocksDBCollection(collection.getPhysical())->primaryIndex()) {}

  // The RocksDB iterator keeps a pointer to _upperBound, so the cursor must
  // stay at its address.
  PrimaryKeyCursor(PrimaryKeyCursor const&) = delete;
  auto operator=(PrimaryKeyCursor const&) -> PrimaryKeyCursor& = delete;

  auto hasEntry() const -> bool { return _iterator->Valid(); }
  auto key() const -> std::string_view {
    return RocksDBKey::primaryKey(_iterator->key());
  }
  auto skip(std::uint64_t count) -> void {
    for (; count > 0 && _iterator->Valid(); --count) {
      _iterator->Next();
      ++_scannedEntries;
    }
  }
  auto scannedEntries() const -> std::uint64_t { return _scannedEntries; }

  // Valid() is also false when the iterator failed. Without this check, a
  // read error would look like the end of the index and silently shorten the
  // sample.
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
          // A scan over a large primary index would otherwise push the
          // block cache entries of other workloads out.
          options.fill_cache = false;
        });
    _iterator->Seek(_bounds.start());
  }

  // _upperBound points into the buffer of _bounds.
  RocksDBKeyBounds _bounds;
  rocksdb::Slice _upperBound;
  std::unique_ptr<rocksdb::Iterator> _iterator;
  std::uint64_t _scannedEntries = 0;
};

auto calcKeySize(std::string_view key) -> std::uint64_t { return key.size(); }

template<typename Key>
auto calcKeySize(sampling::RankedKey<Key> const& entry) -> std::uint64_t {
  return calcKeySize(entry.key);
}

// The slots of a sample: keys, or ranked keys for bottom-k. The memory of
// the keys is tracked for as long as the reservoir holds them, so that
// replaced keys are released at once. An empty slot holds a key of size 0.
template<typename Entry>
class KeyReservoir {
 public:
  // The budget is charged before the slots are allocated. If the
  // allocation fails, the destructor of _memory releases the charge again.
  KeyReservoir(CollectionSampleMemory& memory, std::uint64_t count)
      : _memory(memory, count * sizeof(Entry)), _slots(count) {}

  auto slots() noexcept -> std::span<Entry> { return _slots; }

  template<typename Value>
  auto assign(std::size_t index, Value const& value) -> void {
    _memory.increase(calcKeySize(value));
    _memory.decrease(calcKeySize(_slots[index]));
    _slots[index] = Entry(value);
  }

 private:
  // Declared before the slots, so that it charges their memory before they
  // are allocated and releases it after they are freed.
  CollectionSampleMemoryScope _memory;
  std::vector<Entry> _slots;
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
  static auto skip(PrimaryKeyCursor& cursor, std::uint64_t count) -> void {
    cursor.skip(count);
  }
};

namespace {

// VelocyPack stores strings of up to 126 bytes with a one-byte header and
// longer ones with a nine-byte header. Keys can be up to 254 bytes long.
template<std::ranges::input_range Keys>
auto calcArraySize(Keys const& keys) -> std::uint64_t {
  auto size = std::uint64_t{0};
  for (auto const& key : keys) {
    size += key.size() + (key.size() <= 126 ? 1 : 9);
  }
  return size;
}

// The first keys of a reservoir stay in index order until they are replaced.
// The shuffle removes that order, so that every prefix of the result is a
// uniform sample. It swaps views instead of the strings, because swapping a
// std::string is far slower than swapping a std::string_view.
auto shuffleKeys(sampling::SampleGenerator& rng,
                 std::span<std::string const> keys)
    -> std::vector<std::string_view> {
  auto views = std::vector<std::string_view>(keys.begin(), keys.end());
  sampling::shuffle(rng, std::span{views});
  return views;
}

template<typename Keys>
auto buildKeyArray(Keys const& keys) -> velocypack::Builder {
  auto array = velocypack::Builder{};
  array.openArray(true);
  for (auto const& key : keys) {
    array.add(velocypack::Value(key));
  }
  array.close();
  return array;
}

auto sampleKeysByReservoir(transaction::Methods& trx,
                           LogicalCollection const& collection,
                           std::uint64_t seed, std::uint64_t count,
                           bool shuffle, CollectionSampleMemory& memory)
    -> CollectionSample {
  auto rng = sampling::SampleGenerator{seed};
  auto cursor = PrimaryKeyCursor{trx, collection};
  auto reservoir = KeyReservoir<std::string>{memory, count};
  auto const filled = sampling::fillReservoir(rng, cursor, reservoir);
  cursor.throwOnError();

  auto const keys = reservoir.slots().first(filled);
  auto builderMemory = CollectionSampleMemoryScope{memory};
  builderMemory.increase(calcArraySize(keys));
  if (shuffle) {
    builderMemory.increase(keys.size() * sizeof(std::string_view));
  }
  auto const entries =
      shuffle ? buildKeyArray(shuffleKeys(rng, keys)) : buildKeyArray(keys);
  // The returned copy stays tracked until the request ends.
  memory.increase(entries.size());
  return CollectionSample{.entries = VPackString{entries.slice()},
                          .scannedEntries = cursor.scannedEntries()};
}

auto sampleKeysByRank(transaction::Methods& trx,
                      LogicalCollection const& collection, std::uint64_t seed,
                      std::uint64_t count, CollectionSampleMemory& memory)
    -> CollectionSample {
  auto cursor = PrimaryKeyCursor{trx, collection};
  using Entry = sampling::RankedKey<std::string>;
  auto reservoir = KeyReservoir<Entry>{memory, count};
  auto const filled = sampling::fillBottomK(
      cursor,
      [seed](std::string_view key) {
        return calcCollectionSampleRank(seed, key);
      },
      reservoir);
  cursor.throwOnError();

  auto const keys =
      reservoir.slots().first(filled) | std::views::transform(&Entry::key);
  auto builderMemory = CollectionSampleMemoryScope{memory};
  builderMemory.increase(calcArraySize(keys));
  auto const entries = buildKeyArray(keys);
  // The returned copy stays tracked until the request ends.
  memory.increase(entries.size());
  return CollectionSample{.entries = VPackString{entries.slice()},
                          .scannedEntries = cursor.scannedEntries()};
}

}  // namespace

auto sampleCollection(transaction::Methods& trx,
                      LogicalCollection const& collection,
                      CollectionSampleOptions const& options,
                      CollectionSampleMemory& memory) -> CollectionSample {
  switch (options.format) {
    case CollectionSampleFormat::kKeys:
      switch (options.method) {
        case CollectionSampleMethod::kBottomK:
          return sampleKeysByRank(trx, collection, options.seed, options.count,
                                  memory);
        case CollectionSampleMethod::kReservoir:
          return sampleKeysByReservoir(trx, collection, options.seed,
                                       options.count,
                                       options.shuffle.value_or(true), memory);
      }
  }
  ADB_UNREACHABLE;
}

}  // namespace arangodb
