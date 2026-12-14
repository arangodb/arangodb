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

#include <s2/s2point.h>

#include <velocypack/SharedSlice.h>
#include <velocypack/Slice.h>

#include "Basics/ResultT.h"
#include "RocksDBEngine/RocksDBTypes.h"
#include "VocBase/Identifiers/LocalDocumentId.h"
#include "VocBase/Identifiers/RevisionId.h"

namespace arangodb {

namespace replication2 {
struct LogTerm;
struct LogPayload;
class LogEntry;
}  // namespace replication2

class RocksDBValue {
 public:
  //----------------------------------------------------------------------------
  // SECTION Constructors
  // Each of these simply specifies the correct type and copies the input
  // parameter in an appropriate format into the underlying string buffer.
  //----------------------------------------------------------------------------

  static RocksDBValue Database(VPackSlice data);
  static RocksDBValue Collection(VPackSlice data);
  static RocksDBValue ReplicatedState(VPackSlice data);
  static RocksDBValue PrimaryIndexValue(LocalDocumentId docId,
                                        RevisionId revision);
  static RocksDBValue EdgeIndexValue(std::string_view vertexId);
  static RocksDBValue VPackIndexValue();
  static RocksDBValue VPackIndexValue(VPackSlice data);
  static RocksDBValue MdiIndexValue(VPackSlice data);
  static RocksDBValue UniqueMdiIndexValue(LocalDocumentId docId,
                                          VPackSlice data);
  static RocksDBValue UniqueVPackIndexValue(LocalDocumentId docId);
  static RocksDBValue UniqueVPackIndexValue(LocalDocumentId docId,
                                            VPackSlice data);
  static RocksDBValue VectorIndexValue(VPackSlice data);
  static RocksDBValue VectorIndexValue(uint8_t const* data, size_t size);
  /// @brief Build a v1 (legacy) value for a vector-index entry that carries
  /// stored values: VPack array of {blob(encodedValue), storedValuesSlice}.
  static RocksDBValue VectorIndexValueV1(
      RocksDBVectorIndexEntryValue const& entryValue);
  /// @brief Build a v2 value for a vector-index entry with stored values:
  /// raw concat [encodedValue codeSize bytes][storedValues VPack slice].
  /// Writes straight into the underlying buffer to avoid copying the encoded
  /// vector through an intermediate std::vector.
  static RocksDBValue VectorIndexValueV2(
      uint8_t const* encodedValue, size_t encodedSize,
      velocypack::SharedSlice const& storedValues);
  /// @brief Build a packed list value, see RocksDBVectorIndexPackedList.
  /// storedValues is either empty or has one entry per docId.
  static RocksDBValue VectorIndexPackedList(
      std::span<std::uint64_t const> docIds,
      std::span<std::uint8_t const> codes,
      std::span<velocypack::Slice const> storedValues);
  static RocksDBValue View(VPackSlice data);
  static RocksDBValue KeyGeneratorValue(VPackSlice data);
  static RocksDBValue S2Value(S2Point const& c);
  static RocksDBValue LogEntry(replication2::LogEntry const& entry);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Used to construct an empty value of the given type for retrieval
  //////////////////////////////////////////////////////////////////////////////
  static RocksDBValue Empty(RocksDBEntryType type);

 public:
  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extracts the LocalDocumentId from a value
  ///
  /// May be called only on PrimaryIndexValue values. Other types will throw.
  //////////////////////////////////////////////////////////////////////////////

  static LocalDocumentId documentId(RocksDBValue const&);
  static LocalDocumentId documentId(rocksdb::Slice const&);
  static LocalDocumentId documentId(std::string_view);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extracts the revisionId from a value
  ///
  /// May be called only on PrimaryIndexValue values. Other types will throw.
  //////////////////////////////////////////////////////////////////////////////
  static RevisionId revisionId(RocksDBValue const&);    // throwing
  static RevisionId revisionId(rocksdb::Slice const&);  // throwing
  static bool revisionId(rocksdb::Slice const&, RevisionId& id);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extracts the vertex _to or _from ID (`_key`) from a value
  ///
  /// May be called only on EdgeIndexValue values. Other types will throw.
  //////////////////////////////////////////////////////////////////////////////
  static std::string_view vertexId(rocksdb::Slice const&);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extracts the VelocyPack data from a value
  ///
  /// May be called only values of the following types: Database, Collection,
  /// Document, and View. Other types will throw.
  //////////////////////////////////////////////////////////////////////////////
  static VPackSlice data(RocksDBValue const&);
  static VPackSlice data(rocksdb::Slice const&);
  static VPackSlice data(std::string_view);

  static VPackSlice uniqueIndexStoredValues(rocksdb::Slice const&);
  static VPackSlice indexStoredValues(rocksdb::Slice const&);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Centroid of shape or point on the sphere surface in degrees
  //////////////////////////////////////////////////////////////////////////////
  static S2Point centroid(rocksdb::Slice const&);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extract a VectorIndexEntryValue stored in v1 (legacy VPack) layout.
  //////////////////////////////////////////////////////////////////////////////
  static RocksDBVectorIndexEntryValue vectorIndexEntryValueV1(
      rocksdb::Slice const& slice);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extract a VectorIndexEntryValue stored in v2 (raw concat) layout.
  /// codeSize comes from the index and is fixed across the index's lifetime.
  //////////////////////////////////////////////////////////////////////////////
  static RocksDBVectorIndexEntryValue vectorIndexEntryValueV2(
      rocksdb::Slice const& slice, size_t codeSize);

  /// codeSize comes from the index and is fixed across the index's lifetime.
  static ResultT<RocksDBVectorIndexPackedList> vectorIndexPackedList(
      rocksdb::Slice const& slice, size_t codeSize);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extract the term of a log index value
  //////////////////////////////////////////////////////////////////////////////
  // TODO replace with persistingLogEntry()
  static replication2::LogTerm logTerm(rocksdb::Slice const&);

  //////////////////////////////////////////////////////////////////////////////
  /// @brief Extract the payload
  //////////////////////////////////////////////////////////////////////////////
  // TODO replace with persistingLogEntry()
  static replication2::LogPayload logPayload(rocksdb::Slice const&);

 public:
  RocksDBEntryType type() const noexcept { return _type; }
  //////////////////////////////////////////////////////////////////////////////
  /// @brief Returns a reference to the underlying string buffer.
  //////////////////////////////////////////////////////////////////////////////
  std::string const& string() const { return _buffer; }  // to be used with put
  std::string* buffer() { return &_buffer; }             // to be used with get
  VPackSlice slice() const {
    return VPackSlice(reinterpret_cast<uint8_t const*>(_buffer.data()));
  }  // return a slice

  RocksDBValue(RocksDBEntryType type, rocksdb::Slice slice)
      : _type(type), _buffer(slice.data(), slice.size()) {}

  RocksDBValue(RocksDBValue const&) = delete;
  RocksDBValue& operator=(RocksDBValue const&) = delete;

  RocksDBValue(RocksDBValue&& other) noexcept
      : _type(other._type), _buffer(std::move(other._buffer)) {}

  RocksDBValue& operator=(RocksDBValue&& other) noexcept {
    TRI_ASSERT(_type == other._type || _type == RocksDBEntryType::Placeholder);
    _type = other._type;
    _buffer = std::move(other._buffer);
    return *this;
  }

 private:
  explicit RocksDBValue(RocksDBEntryType type);
  RocksDBValue(RocksDBEntryType type, LocalDocumentId docId,
               RevisionId revision);
  RocksDBValue(RocksDBEntryType type, LocalDocumentId docId, VPackSlice data);
  RocksDBValue(RocksDBEntryType type, VPackSlice data);
  RocksDBValue(RocksDBEntryType type, std::string_view data);
  RocksDBValue(RocksDBEntryType type, replication2::LogEntry const&);
  explicit RocksDBValue(S2Point const&);
  explicit RocksDBValue(char const* codeData, std::size_t codeSize);

  static RocksDBEntryType type(char const* data, size_t size);
  static LocalDocumentId documentId(char const* data, uint64_t size);
  static std::string_view vertexId(char const* data, size_t size);
  static VPackSlice data(char const* data, size_t size);

  RocksDBEntryType _type;
  std::string _buffer;
};

}  // namespace arangodb
