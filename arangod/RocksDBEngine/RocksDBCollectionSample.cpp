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

#include "RocksDBEngine/RocksDBCollection.h"
#include "RocksDBEngine/RocksDBCommon.h"
#include "RocksDBEngine/RocksDBKey.h"
#include "RocksDBEngine/RocksDBKeyBounds.h"
#include "RocksDBEngine/RocksDBPrimaryIndex.h"
#include "RocksDBEngine/RocksDBTransactionMethods.h"
#include "RocksDBEngine/RocksDBTransactionState.h"
#include "Sampling/Sampling.h"
#include "Transaction/Methods.h"
#include "VocBase/LogicalCollection.h"

#include <rocksdb/iterator.h>
#include <velocypack/Builder.h>

#include <memory>
#include <string_view>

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

auto sampleKeys(transaction::Methods& trx, LogicalCollection const& collection,
                std::uint64_t seed, std::uint64_t count) -> CollectionSample {
  auto rng = sampling::SampleGenerator{seed};
  auto cursor = PrimaryKeyCursor{trx, collection};
  auto const keys = sampling::sampleReservoir<std::string>(rng, cursor, count);
  cursor.throwOnError();

  auto entries = velocypack::Builder{};
  entries.openArray();
  for (auto const& key : keys) {
    entries.add(velocypack::Value(key));
  }
  entries.close();
  return CollectionSample{.entries = VPackString{entries.slice()},
                          .scannedEntries = cursor.scannedEntries()};
}

}  // namespace

auto sampleCollection(transaction::Methods& trx,
                      LogicalCollection const& collection,
                      CollectionSampleOptions const& options)
    -> CollectionSample {
  switch (options.format) {
    case CollectionSampleFormat::kKeys:
      return sampleKeys(trx, collection, options.seed, options.count);
  }
  ADB_UNREACHABLE;
}

}  // namespace arangodb
