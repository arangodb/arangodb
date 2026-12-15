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

#include <rocksdb/slice.h>
#include <velocypack/Builder.h>
#include <velocypack/SharedSlice.h>
#include "Basics/Endian.h"
#include "Inspection/Blob.h"

#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace arangodb {

////////////////////////////////////////////////////////////////////////////////
/// Used to keep track of current key type in RocksDBKey and RocksDBKeyBounds
/// Should not be written to disk from 3.2 milestone 1 onwards
////////////////////////////////////////////////////////////////////////////////
enum class RocksDBEntryType : char {
  Placeholder = '\0',
  Database = '0',
  Collection = '1',
  CounterValue = '2',
  Document = '3',
  PrimaryIndexValue = '4',
  EdgeIndexValue = '5',
  VPackIndexValue = '6',
  UniqueVPackIndexValue = '7',
  SettingsValue = '8',
  ReplicationApplierConfig = '9',
  FulltextIndexValue = ':',
  LegacyGeoIndexValue = ';',
  IndexEstimateValue = '<',
  KeyGeneratorValue = '=',
  View = '>',
  GeoIndexValue = '?',
  LogEntry = 'L',
  // RevisionTreeValue = '@', // pre-3.8 GA revision trees. do not use or reuse!
  // RevisionTreeValue = '/', // pre-3.8 GA revision trees. do not use or reuse!
  RevisionTreeValue = '*',
  ReplicatedState = 's',
  MdiIndexValue = 'z',
  UniqueMdiIndexValue = 'Z',
  MdiVPackIndexValue = 'w',
  UniqueMdiVPackIndexValue = 'W',
  VectorVPackIndexValue = 'v',
};

std::string_view rocksDBEntryTypeName(RocksDBEntryType);

////////////////////////////////////////////////////////////////////////////////
/// Used to for various metadata in the write-ahead-log
/// @note for deprecated values please leave the value in the enum as a comment
////////////////////////////////////////////////////////////////////////////////
enum class RocksDBLogType : char {
  Invalid = 0,
  DatabaseCreate = '1',
  DatabaseDrop = '2',
  CollectionCreate = '3',
  CollectionDrop = '4',
  CollectionRename = '5',
  CollectionChange = '6',
  IndexCreate = '7',
  IndexDrop = '8',
  ViewCreate = '9',
  ViewDrop = ':',
  ViewChange = ';',
  BeginTransaction = '<',
  DocumentOperationsPrologue = '=',  // <- deprecated
  DocumentRemove = '>',              // <- deprecated
  SinglePut = '?',
  SingleRemove = '@',                  // <- deprecated
  DocumentRemoveAsPartOfUpdate = 'A',  // <- deprecated
  // 'C' deprecated
  CommitTransaction = 'D',
  DocumentRemoveV2 = 'E',
  SingleRemoveV2 = 'F',
  CollectionTruncate = 'G',
  FlushSync = 'H',  // @see FlushFeature
  TrackedDocumentInsert = 'I',
  TrackedDocumentRemove = 'J',
};

/// @brief settings keys
enum class RocksDBSettingsType : char {
  Invalid = 0,
  Version = 'V',
  ServerTick = 'S',
  Endianness = 'E',
  ExtendedNamesIndexes = 'W',
  ExtendedNamesDatabases = 'X',
  ExtendedNamesCollections = 'Y',
  ExtendedNamesViews = 'Z',
};

/// @brief endianess value
enum class RocksDBEndianness : char { Invalid = 0, Little = 'L', Big = 'B' };

std::string_view rocksDBEndiannessString(RocksDBEndianness value);

/// @brief rocksdb format version
char rocksDBFormatVersion();

std::string_view rocksDBLogTypeName(RocksDBLogType);
rocksdb::Slice const& rocksDBSlice(RocksDBEntryType const& type);

struct RocksDBVectorIndexEntryValue {
  std::vector<uint8_t> encodedValue;
  velocypack::SharedSlice storedValues;

  void clear() {
    storedValues = {};
    encodedValue.clear();
  }

  template<class Inspector>
  friend inline auto inspect(Inspector& f, RocksDBVectorIndexEntryValue& x) {
    auto pair = std::make_pair(inspection::blob((x.encodedValue)),
                               std::ref(x.storedValues));
    return f.apply(pair);
  }
};

/// @brief Packed list value of a vector index (FormatVersion::kV3), viewing
/// the bytes of the value it was decoded from. Layout, little endian:
/// [u32 count][count x u64 docId][count x codeSize codes]
/// [count x u32 storedValues end offset][storedValues VPack]
/// The storedValues part is absent when the index has none.
struct RocksDBVectorIndexPackedList {
  std::uint32_t count{0};
  std::span<std::uint8_t const> docIds;
  std::span<std::uint8_t const> codes;
  std::span<std::uint8_t const> storedValueEnds;
  std::span<std::uint8_t const> storedValues;

  bool hasStoredValues() const noexcept { return !storedValueEnds.empty(); }

  std::uint64_t docId(std::size_t i) const noexcept {
    return read<std::uint64_t>(docIds, i);
  }

  velocypack::Slice storedValue(std::size_t i) const noexcept {
    std::size_t const start =
        i == 0 ? 0 : read<std::uint32_t>(storedValueEnds, i - 1);
    return velocypack::Slice(storedValues.data() + start);
  }

 private:
  template<typename T>
  static T read(std::span<std::uint8_t const> data, std::size_t i) noexcept {
    T value;
    std::memcpy(&value, data.data() + i * sizeof(T), sizeof(T));
    return basics::littleToHost(value);
  }
};

}  // namespace arangodb
