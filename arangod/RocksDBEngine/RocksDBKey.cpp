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

#include "RocksDBKey.h"
#include "Basics/Exceptions.h"
#include "Replication2/ReplicatedLog/LogCommon.h"
#include "RocksDBEngine/RocksDBFormat.h"
#include "RocksDBEngine/RocksDBTypes.h"
#include "VectorIndex/Definition.h"
#include "Zkd/ZkdHelper.h"

#include <cstdint>
#include <iostream>
#include <limits>

using namespace arangodb;
using namespace arangodb::rocksutils;

namespace {

/// @brief Sentinel key slot for the per-index metadata record. Picked from
/// the top of the uint64 range to stay within (indexId, indexId+1) bounds
/// used by removeLargeRange on drop and never collide with an IVF list
/// number.
constexpr std::uint64_t vectorIndexMetadataSlot(
    vector::FormatVersion version) noexcept {
  switch (version) {
    case vector::FormatVersion::kV1:
      return std::numeric_limits<std::uint64_t>::max();
    case vector::FormatVersion::kV2:
      return std::numeric_limits<std::uint64_t>::max() - 1;
    case vector::FormatVersion::kV3:
      return std::numeric_limits<std::uint64_t>::max() - 2;
  }
}

}  // namespace

const char RocksDBKey::_stringSeparator = '\0';

RocksDBKey::RocksDBKey(ThreadLocalStringLeaser::Lease lease)
    : _type(RocksDBEntryType::Document),  // placeholder
      _local(),
      _lease(std::move(lease)),
      _buffer(_lease->get()) {}

RocksDBKey::RocksDBKey(rocksdb::Slice slice)
    : _type(static_cast<RocksDBEntryType>(slice.data()[0])),
      _local(slice.data(), slice.size()),
      _buffer(&_local) {}

RocksDBKey::RocksDBKey(RocksDBKey&& other) noexcept
    : _type(other._type), _local(), _buffer(&_local) {
  _local.assign(std::move(*(other._buffer)));
  other._lease.reset();
  other._buffer = &(other._local);
}

/// @brief verify that a key actually contains the given local document id
bool RocksDBKey::containsLocalDocumentId(LocalDocumentId documentId) const {
  switch (_type) {
    case RocksDBEntryType::Document:
    case RocksDBEntryType::EdgeIndexValue:
    case RocksDBEntryType::VPackIndexValue:
    case RocksDBEntryType::FulltextIndexValue:
    case RocksDBEntryType::GeoIndexValue: {
      // create a temporary string containing the stringified local document id
      std::string buffer;
      uint64ToPersistent(buffer, documentId.id());
      // and now check if the key actually contains this local document id
      return _buffer->find(buffer) != std::string::npos;
    }

    default: {
      // we should never never get here
      TRI_ASSERT(false);
    }
  }

  return false;
}

void RocksDBKey::constructFromBuffer(std::string_view buffer) {
  // we don't know what the exact type is. we will simply take
  // over the data from the incoming buffer
  _type = RocksDBEntryType::Placeholder;
  size_t keyLength = buffer.size();
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->append(buffer.data(), buffer.size());
}

void RocksDBKey::constructMdiIndexValue(uint64_t indexId,
                                        velocypack::Slice prefix,
                                        zkd::byte_string const& value) {
  _type = RocksDBEntryType::MdiIndexValue;
  size_t keyLength = sizeof(uint64_t) + value.size() + prefix.byteSize();
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(reinterpret_cast<char const*>(prefix.begin()),
                  prefix.byteSize());
  auto sv = std::string_view{reinterpret_cast<const char*>(value.data()),
                             value.size()};
  _buffer->append(sv.data(), sv.size());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructMdiIndexValue(uint64_t indexId,
                                        velocypack::Slice prefix,
                                        zkd::byte_string const& value,
                                        LocalDocumentId documentId) {
  _type = RocksDBEntryType::MdiIndexValue;
  size_t keyLength =
      sizeof(uint64_t) + value.size() + sizeof(uint64_t) + prefix.byteSize();
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(reinterpret_cast<char const*>(prefix.begin()),
                  prefix.byteSize());
  auto sv = std::string_view{reinterpret_cast<const char*>(value.data()),
                             value.size()};
  _buffer->append(sv.data(), sv.size());
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructMdiIndexValue(uint64_t indexId,
                                        zkd::byte_string const& value) {
  _type = RocksDBEntryType::MdiIndexValue;
  size_t keyLength = sizeof(uint64_t) + value.size();
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  auto sv = std::string_view{reinterpret_cast<const char*>(value.data()),
                             value.size()};
  _buffer->append(sv.data(), sv.size());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructMdiIndexValue(uint64_t indexId,
                                        zkd::byte_string const& value,
                                        LocalDocumentId documentId) {
  _type = RocksDBEntryType::MdiIndexValue;
  size_t keyLength = sizeof(uint64_t) + value.size() + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  auto sv = std::string_view{reinterpret_cast<const char*>(value.data()),
                             value.size()};
  _buffer->append(sv.data(), sv.size());
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructVectorIndexValue(uint64_t indexId,
                                           std::uint64_t listNumber) {
  _type = RocksDBEntryType::VectorVPackIndexValue;
  // Key contains: indexId(uint64_t) + listNumber(uint64_t)
  size_t keyLength = sizeof(uint64_t) + sizeof(std::uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);

  uint64ToPersistent(*_buffer, indexId);
  uint64ToPersistent(*_buffer, listNumber);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructVectorIndexTrainedData(
    uint64_t indexId, vector::FormatVersion version) {
  _type = RocksDBEntryType::VectorVPackIndexValue;
  size_t constexpr keyLength = sizeof(uint64_t) + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  uint64ToPersistent(*_buffer, vectorIndexMetadataSlot(version));
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructVectorIndexPackedList(uint64_t indexId,
                                                std::uint64_t centroidId) {
  _type = RocksDBEntryType::VectorVPackIndexValue;
  size_t constexpr keyLength = sizeof(uint64_t) + sizeof(std::uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  uint64ToPersistent(*_buffer, centroidId);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructVectorIndexValue(uint64_t indexId,
                                           std::uint64_t listNumber,
                                           LocalDocumentId documentId) {
  _type = RocksDBEntryType::VectorVPackIndexValue;
  // Key contains: indexId(uint64_t) + listNumber(uint64_t) +
  // documentId(uint64_t)
  size_t keyLength = sizeof(uint64_t) + sizeof(std::uint64_t) +
                     sizeof(LocalDocumentId::BaseType);
  _buffer->clear();
  _buffer->reserve(keyLength);

  uint64ToPersistent(*_buffer, indexId);
  uint64ToPersistent(*_buffer, listNumber);
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructDatabase(TRI_voc_tick_t databaseId) {
  TRI_ASSERT(databaseId != 0);
  _type = RocksDBEntryType::Database;
  size_t keyLength = sizeof(char) + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, databaseId);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructCollection(TRI_voc_tick_t databaseId,
                                     DataSourceId collectionId) {
  TRI_ASSERT(databaseId != 0 && collectionId.isSet());
  _type = RocksDBEntryType::Collection;
  size_t keyLength = sizeof(char) + 2 * sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, databaseId);
  uint64ToPersistent(*_buffer, collectionId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructDocument(uint64_t objectId,
                                   LocalDocumentId documentId) {
  TRI_ASSERT(objectId != 0);
  _type = RocksDBEntryType::Document;
  size_t keyLength = 2 * sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, objectId);
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructPrimaryIndexValue(uint64_t indexId,
                                            std::string_view primaryKey) {
  TRI_ASSERT(indexId != 0 && !primaryKey.empty());
  _type = RocksDBEntryType::PrimaryIndexValue;
  size_t keyLength = sizeof(uint64_t) + primaryKey.size();
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(primaryKey.data(), primaryKey.size());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructEdgeIndexValue(uint64_t indexId,
                                         std::string_view vertexId,
                                         LocalDocumentId documentId) {
  TRI_ASSERT(indexId != 0 && !vertexId.empty());
  _type = RocksDBEntryType::EdgeIndexValue;
  size_t keyLength = (sizeof(uint64_t) + sizeof(char)) * 2 + vertexId.size();
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(vertexId.data(), vertexId.length());
  _buffer->push_back(_stringSeparator);
  uint64ToPersistent(*_buffer, documentId.id());
  _buffer->push_back(0xFFU);  // high-byte for prefix extractor
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructVPackIndexValue(uint64_t indexId,
                                          VPackSlice indexValues,
                                          LocalDocumentId documentId) {
  TRI_ASSERT(indexId != 0 && !indexValues.isNone());
  _type = RocksDBEntryType::VPackIndexValue;
  size_t const byteSize = static_cast<size_t>(indexValues.byteSize());
  size_t keyLength = 2 * sizeof(uint64_t) + byteSize;
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(reinterpret_cast<char const*>(indexValues.begin()), byteSize);
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructUniqueVPackIndexValue(uint64_t indexId,
                                                VPackSlice indexValues) {
  TRI_ASSERT(indexId != 0 && !indexValues.isNone());
  _type = RocksDBEntryType::UniqueVPackIndexValue;
  size_t const byteSize = static_cast<size_t>(indexValues.byteSize());
  size_t keyLength = sizeof(uint64_t) + byteSize;
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(reinterpret_cast<char const*>(indexValues.begin()), byteSize);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructFulltextIndexValue(uint64_t indexId,
                                             std::string_view const& word,
                                             LocalDocumentId documentId) {
  TRI_ASSERT(indexId != 0 && !word.empty());
  _type = RocksDBEntryType::FulltextIndexValue;
  size_t keyLength = sizeof(uint64_t) * 2 + word.size() + sizeof(char);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  _buffer->append(word.data(), word.length());
  _buffer->push_back(_stringSeparator);
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

//////////////////////////////////////////////////////////////////////////////
/// @brief Create a fully-specified key for an S2CellId
//////////////////////////////////////////////////////////////////////////////
void RocksDBKey::constructGeoIndexValue(uint64_t indexId, uint64_t value,
                                        LocalDocumentId documentId) {
  TRI_ASSERT(indexId != 0);
  _type = RocksDBEntryType::GeoIndexValue;
  size_t keyLength = 3 * sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, indexId);
  uintToPersistentBigEndian<uint64_t>(*_buffer, value);  // always big endian
  uint64ToPersistent(*_buffer, documentId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructView(TRI_voc_tick_t databaseId, DataSourceId viewId) {
  TRI_ASSERT(databaseId != 0 && viewId.isSet());
  _type = RocksDBEntryType::View;
  size_t keyLength = sizeof(char) + 2 * sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, databaseId);
  uint64ToPersistent(*_buffer, viewId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructCounterValue(uint64_t objectId) {
  TRI_ASSERT(objectId != 0);
  _type = RocksDBEntryType::CounterValue;
  size_t keyLength = sizeof(char) + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, objectId);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructSettingsValue(RocksDBSettingsType st) {
  TRI_ASSERT(st != RocksDBSettingsType::Invalid);
  _type = RocksDBEntryType::SettingsValue;
  size_t keyLength = 2;
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  _buffer->push_back(static_cast<char>(st));
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructIndexEstimateValue(uint64_t collectionObjectId) {
  TRI_ASSERT(collectionObjectId != 0);
  _type = RocksDBEntryType::IndexEstimateValue;
  size_t keyLength = sizeof(char) + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, collectionObjectId);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructKeyGeneratorValue(uint64_t objectId) {
  TRI_ASSERT(objectId != 0);
  _type = RocksDBEntryType::KeyGeneratorValue;
  size_t keyLength = sizeof(char) + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, objectId);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructRevisionTreeValue(uint64_t collectionObjectId) {
  TRI_ASSERT(collectionObjectId != 0);
  _type = RocksDBEntryType::RevisionTreeValue;
  size_t keyLength = sizeof(char) + sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, collectionObjectId);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructLogEntry(uint64_t objectId,
                                   replication2::LogIndex idx) {
  TRI_ASSERT(objectId != 0);
  _type = RocksDBEntryType::LogEntry;
  size_t keyLength = 2 * sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  uint64ToPersistent(*_buffer, objectId);
  uintToPersistentBigEndian<uint64_t>(*_buffer, idx.value);
  TRI_ASSERT(_buffer->size() == keyLength);
}

void RocksDBKey::constructReplicatedState(
    TRI_voc_tick_t databaseId, arangodb::replication2::LogId stateId) {
  TRI_ASSERT(databaseId != 0);
  _type = RocksDBEntryType::ReplicatedState;
  size_t keyLength = sizeof(char) + 2 * sizeof(uint64_t);
  _buffer->clear();
  _buffer->reserve(keyLength);
  _buffer->push_back(static_cast<char>(_type));
  uint64ToPersistent(*_buffer, databaseId);
  uint64ToPersistent(*_buffer, stateId.id());
  TRI_ASSERT(_buffer->size() == keyLength);
}

// ========================= Member methods ===========================

RocksDBEntryType RocksDBKey::type(RocksDBKey const& key) {
  return type(key._buffer->data(), key._buffer->size());
}

uint64_t RocksDBKey::definitionsObjectId(rocksdb::Slice const& s) {
  TRI_ASSERT(s.size() >= (sizeof(char) + sizeof(uint64_t)));
  return uint64FromPersistent(s.data() + sizeof(char));
}

TRI_voc_tick_t RocksDBKey::databaseId(RocksDBKey const& key) {
  return databaseId(key._buffer->data(), key._buffer->size());
}

TRI_voc_tick_t RocksDBKey::databaseId(rocksdb::Slice const& slice) {
  return databaseId(slice.data(), slice.size());
}

DataSourceId RocksDBKey::collectionId(RocksDBKey const& key) {
  return collectionId(key._buffer->data(), key._buffer->size());
}

DataSourceId RocksDBKey::collectionId(rocksdb::Slice const& slice) {
  return collectionId(slice.data(), slice.size());
}

uint64_t RocksDBKey::objectId(RocksDBKey const& key) {
  return objectId(key._buffer->data(), key._buffer->size());
}

uint64_t RocksDBKey::objectId(rocksdb::Slice const& slice) {
  return objectId(slice.data(), slice.size());
}

DataSourceId RocksDBKey::viewId(RocksDBKey const& key) {
  return viewId(key._buffer->data(), key._buffer->size());
}

DataSourceId RocksDBKey::viewId(rocksdb::Slice const& slice) {
  return viewId(slice.data(), slice.size());
}

LocalDocumentId RocksDBKey::documentId(rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.size() == 2 * sizeof(uint64_t));
  // last 8 bytes should be the LocalDocumentId
  return LocalDocumentId(uint64FromPersistent(slice.data() + sizeof(uint64_t)));
}

LocalDocumentId RocksDBKey::indexDocumentId(rocksdb::Slice const slice) {
  char const* data = slice.data();
  size_t const size = slice.size();
  TRI_ASSERT(size >= (2 * sizeof(uint64_t)));
  // last 8 bytes should be the LocalDocumentId
  return LocalDocumentId(uint64FromPersistent(data + size - sizeof(uint64_t)));
}

LocalDocumentId RocksDBKey::edgeDocumentId(rocksdb::Slice const slice) {
  char const* data = slice.data();
  size_t const size = slice.size();
  TRI_ASSERT(size >= (sizeof(char) * 3 + 2 * sizeof(uint64_t)));
  // 1 byte prefix + 8 byte objectID + _from/_to + 1 byte \0
  // + 8 byte revision ID + 1-byte 0xff
  return LocalDocumentId(
      uint64FromPersistent(data + size - sizeof(uint64_t) - sizeof(char)));
}

std::string_view RocksDBKey::primaryKey(RocksDBKey const& key) {
  return primaryKey(key._buffer->data(), key._buffer->size());
}

std::string_view RocksDBKey::primaryKey(rocksdb::Slice const& slice) {
  return primaryKey(slice.data(), slice.size());
}

std::string_view RocksDBKey::vertexId(RocksDBKey const& key) {
  return vertexId(key._buffer->data(), key._buffer->size());
}

std::string_view RocksDBKey::vertexId(rocksdb::Slice const& slice) {
  return vertexId(slice.data(), slice.size());
}

VPackSlice RocksDBKey::indexedVPack(RocksDBKey const& key) {
  return indexedVPack(key._buffer->data(), key._buffer->size());
}

VPackSlice RocksDBKey::indexedVPack(rocksdb::Slice const& slice) {
  return indexedVPack(slice.data(), slice.size());
}

uint64_t RocksDBKey::geoValue(rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.size() == sizeof(uint64_t) * 3);
  return uintFromPersistentBigEndian<uint64_t>(slice.data() + sizeof(uint64_t));
}

replication2::LogIndex RocksDBKey::logIndex(rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.size() == 2 * sizeof(uint64_t));
  return replication2::LogIndex{
      uintFromPersistentBigEndian<uint64_t>(slice.data() + sizeof(uint64_t))};
}

replication2::LogIndex RocksDBKey::logIndex(RocksDBKey const& key) {
  return RocksDBKey::logIndex(key.string());
}

// ====================== Private Methods ==========================

TRI_voc_tick_t RocksDBKey::databaseId(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size >= sizeof(char));
  RocksDBEntryType type = RocksDBKey::type(data, size);
  switch (type) {
    case RocksDBEntryType::Database:
    case RocksDBEntryType::Collection:
    case RocksDBEntryType::View:
    case RocksDBEntryType::ReplicatedState:
    case RocksDBEntryType::ReplicationApplierConfig: {
      TRI_ASSERT(size >= (sizeof(char) + sizeof(uint64_t)));
      return uint64FromPersistent(data + sizeof(char));
    }

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_TYPE_ERROR);
  }
}

DataSourceId RocksDBKey::collectionId(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size >= sizeof(char));
  RocksDBEntryType type = RocksDBKey::type(data, size);
  switch (type) {
    case RocksDBEntryType::Collection:
    case RocksDBEntryType::View: {
      TRI_ASSERT(size >= (sizeof(char) + (2 * sizeof(uint64_t))));
      return DataSourceId{
          uint64FromPersistent(data + sizeof(char) + sizeof(uint64_t))};
    }

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_TYPE_ERROR);
  }
}

DataSourceId RocksDBKey::viewId(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size >= sizeof(char));
  RocksDBEntryType type = RocksDBKey::type(data, size);
  switch (type) {
    case RocksDBEntryType::View: {
      TRI_ASSERT(size >= (sizeof(char) + (2 * sizeof(uint64_t))));
      return DataSourceId{
          uint64FromPersistent(data + sizeof(char) + sizeof(uint64_t))};
    }

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_TYPE_ERROR);
  }
}

uint64_t RocksDBKey::objectId(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size >= sizeof(uint64_t));
  return uint64FromPersistent(data);
}

std::string_view RocksDBKey::primaryKey(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size > sizeof(uint64_t));
  return std::string_view(data + sizeof(uint64_t), size - sizeof(uint64_t));
}

std::string_view RocksDBKey::vertexId(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size > sizeof(uint64_t) * 2);
  // 8 byte objectID + _from/_to + 1 byte \0 +
  // 8 byte revision ID + 1-byte 0xff
  size_t keySize = size - (sizeof(char) + sizeof(uint64_t)) * 2;
  return std::string_view(data + sizeof(uint64_t), keySize);
}

VPackSlice RocksDBKey::indexedVPack(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size > sizeof(uint64_t)) << "size = " << size;
  return VPackSlice(reinterpret_cast<uint8_t const*>(data) + sizeof(uint64_t));
}

zkd::byte_string_view RocksDBKey::mdiVPackIndexCurveValue(char const* data,
                                                          size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size > 2 * sizeof(uint64_t));
  auto* vpack = reinterpret_cast<const char*>(data) + sizeof(uint64_t);
  auto vpackSize =
      VPackSlice(reinterpret_cast<const uint8_t*>(vpack)).byteSize();
  auto* curve = vpack + vpackSize;

  auto curveSize = std::distance(curve, data + size - sizeof(uint64_t));
  TRI_ASSERT(size ==
             sizeof(uint64_t) + vpackSize + curveSize + sizeof(uint64_t));
  return zkd::byte_string_view(reinterpret_cast<const std::byte*>(curve),
                               curveSize);
}

zkd::byte_string_view RocksDBKey::mdiUniqueVPackIndexCurveValue(
    char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  // In this case, there is no local document id at the end
  auto* vpack = reinterpret_cast<const char*>(data) + sizeof(uint64_t);
  auto vpackSize =
      VPackSlice(reinterpret_cast<const uint8_t*>(vpack)).byteSize();
  auto* curve = vpack + vpackSize;

  auto curveSize = std::distance(curve, data + size);
  TRI_ASSERT(size == sizeof(uint64_t) + vpackSize + curveSize);
  return zkd::byte_string_view(reinterpret_cast<const std::byte*>(curve),
                               curveSize);
}

zkd::byte_string_view RocksDBKey::mdiIndexCurveValue(char const* data,
                                                     size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size > 2 * sizeof(uint64_t));
  return zkd::byte_string_view(
      reinterpret_cast<const std::byte*>(data) + sizeof(uint64_t),
      size - 2 * sizeof(uint64_t));
}

zkd::byte_string_view RocksDBKey::mdiUniqueIndexCurveValue(char const* data,
                                                           size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size > sizeof(uint64_t));
  return zkd::byte_string_view(
      reinterpret_cast<const std::byte*>(data) + sizeof(uint64_t),
      size - sizeof(uint64_t));
}

zkd::byte_string_view RocksDBKey::mdiVPackIndexCurveValue(
    const rocksdb::Slice& slice) {
  return mdiVPackIndexCurveValue(slice.data(), slice.size());
}

zkd::byte_string_view RocksDBKey::mdiUniqueVPackIndexCurveValue(
    const rocksdb::Slice& slice) {
  return mdiUniqueVPackIndexCurveValue(slice.data(), slice.size());
}

zkd::byte_string_view RocksDBKey::mdiIndexCurveValue(
    const rocksdb::Slice& slice) {
  return mdiIndexCurveValue(slice.data(), slice.size());
}

zkd::byte_string_view RocksDBKey::mdiUniqueIndexCurveValue(
    const rocksdb::Slice& slice) {
  return mdiUniqueIndexCurveValue(slice.data(), slice.size());
}

std::uint64_t RocksDBKey::vectorVPackIndexListValue(
    rocksdb::Slice const& slice) {
  return vectorVPackIndexListValue(slice.data(), slice.size());
}

std::uint64_t RocksDBKey::vectorVPackIndexListValue(char const* data,
                                                    std::uint64_t size) {
  TRI_ASSERT(data != nullptr);
  constexpr auto vectorIndexKeySize =
      sizeof(std::uint64_t) + sizeof(std::uint64_t) + sizeof(std::uint64_t);
  TRI_ASSERT(size == vectorIndexKeySize);

  return uint64FromPersistent(data + size - sizeof(std::uint64_t));
}

std::uint64_t RocksDBKey::vectorIndexPackedListCentroid(
    rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.size() == sizeof(std::uint64_t) + sizeof(std::uint64_t));
  return uint64FromPersistent(slice.data() + sizeof(std::uint64_t));
}

namespace arangodb {

std::ostream& operator<<(std::ostream& stream, RocksDBKey const& key) {
  stream << "[key type: "
         << arangodb::rocksDBEntryTypeName(RocksDBKey::type(key)) << " ";

  auto dump = [&stream](rocksdb::Slice const& slice) {
    size_t const n = slice.size();

    for (size_t i = 0; i < n; ++i) {
      stream << "0x";

      uint8_t const value = static_cast<uint8_t>(slice[i]);
      uint8_t x = value / 16;
      stream << static_cast<char>((x < 10 ? ('0' + x) : ('a' + x - 10)));
      x = value % 16;
      stream << static_cast<char>(x < 10 ? ('0' + x) : ('a' + x - 10));

      if (i + 1 != n) {
        stream << " ";
      }
    }
  };

  dump(key.string());
  stream << "]";

  return stream;
}
}  // namespace arangodb
