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

#include "RocksDBValue.h"
#include <velocypack/Slice.h>
#include <velocypack/Builder.h>

#include "ApplicationFeatures/ApplicationServer.h"
#include "Basics/Exceptions.h"
#include "Basics/StaticStrings.h"
#include "Basics/StringUtils.h"
#include "Inspection/VPack.h"
#include "Replication2/ReplicatedLog/LogEntry.h"
#include "RocksDBEngine/RocksDBFormat.h"
#include "Transaction/Helpers.h"

#include <absl/strings/str_cat.h>

#include <limits>

using namespace arangodb;
using namespace arangodb::rocksutils;

namespace {
uint64_t doubleToInt(double d) {
  uint64_t i;
  static_assert(sizeof(i) == sizeof(d));
  std::memcpy(&i, &d, sizeof(i));
  return i;
}

double intToDouble(uint64_t i) {
  double d;
  static_assert(sizeof(i) == sizeof(d));
  std::memcpy(&d, &i, sizeof(d));
  return d;
}

constexpr std::size_t kPackedListHeaderSize = sizeof(std::uint32_t);

template<typename T>
void appendLittle(std::string& out, T value) {
  value = basics::hostToLittle(value);
  out.append(reinterpret_cast<char const*>(&value), sizeof(value));
}

std::uint32_t readLittle32(std::uint8_t const* p) {
  std::uint32_t value;
  std::memcpy(&value, p, sizeof(value));
  return basics::littleToHost(value);
}
}  // namespace

RocksDBValue RocksDBValue::Database(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::Database, data);
}

RocksDBValue RocksDBValue::Collection(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::Collection, data);
}

RocksDBValue RocksDBValue::ReplicatedState(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::ReplicatedState, data);
}

RocksDBValue RocksDBValue::PrimaryIndexValue(LocalDocumentId docId,
                                             RevisionId rev) {
  return RocksDBValue(RocksDBEntryType::PrimaryIndexValue, docId, rev);
}

RocksDBValue RocksDBValue::EdgeIndexValue(std::string_view vertexId) {
  return RocksDBValue(RocksDBEntryType::EdgeIndexValue, vertexId);
}

RocksDBValue RocksDBValue::VPackIndexValue() {
  return RocksDBValue(RocksDBEntryType::VPackIndexValue);
}

RocksDBValue RocksDBValue::VPackIndexValue(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::VPackIndexValue, data);
}

RocksDBValue RocksDBValue::MdiIndexValue(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::MdiIndexValue, data);
}

RocksDBValue RocksDBValue::UniqueMdiIndexValue(LocalDocumentId docId,
                                               VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::UniqueMdiIndexValue, docId, data);
}

RocksDBValue RocksDBValue::UniqueVPackIndexValue(LocalDocumentId docId) {
  return RocksDBValue(RocksDBEntryType::UniqueVPackIndexValue, docId,
                      RevisionId::none());
}

RocksDBValue RocksDBValue::UniqueVPackIndexValue(LocalDocumentId docId,
                                                 VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::UniqueVPackIndexValue, docId, data);
}

RocksDBValue RocksDBValue::VectorIndexValue(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::VectorVPackIndexValue, data);
}

RocksDBValue RocksDBValue::VectorIndexValue(uint8_t const* data, size_t size) {
  // Store raw encoded vector data directly without VPack overhead
  return RocksDBValue(reinterpret_cast<char const*>(data), size);
}

RocksDBValue RocksDBValue::VectorIndexValueV1(
    RocksDBVectorIndexEntryValue const& entryValue) {
  velocypack::Builder builder;
  velocypack::serialize(builder, entryValue);
  return RocksDBValue(RocksDBEntryType::VectorVPackIndexValue, builder.slice());
}

RocksDBValue RocksDBValue::VectorIndexValueV2(
    uint8_t const* encodedValue, size_t encodedSize,
    velocypack::SharedSlice const& storedValues) {
  RocksDBValue value(RocksDBEntryType::VectorVPackIndexValue);
  auto storedSlice = storedValues.slice();
  size_t const storedSize = static_cast<size_t>(storedSlice.byteSize());
  value._buffer.reserve(encodedSize + storedSize);
  value._buffer.append(reinterpret_cast<char const*>(encodedValue),
                       encodedSize);
  value._buffer.append(reinterpret_cast<char const*>(storedSlice.start()),
                       storedSize);
  return value;
}

RocksDBValue RocksDBValue::VectorIndexPackedList(
    std::span<std::uint64_t const> docIds, std::span<std::uint8_t const> codes,
    std::span<velocypack::Slice const> storedValues) {
  TRI_ASSERT(storedValues.empty() || storedValues.size() == docIds.size());
  TRI_ASSERT(docIds.empty() ? codes.empty()
                            : codes.size() % docIds.size() == 0);

  std::size_t storedSize = 0;
  for (auto const& slice : storedValues) {
    storedSize += slice.byteSize();
  }

  RocksDBValue value(RocksDBEntryType::VectorVPackIndexValue);
  auto& buffer = value._buffer;
  buffer.reserve(kPackedListHeaderSize + docIds.size() * sizeof(std::uint64_t) +
                 codes.size() + storedValues.size() * sizeof(std::uint32_t) +
                 storedSize);
  appendLittle(buffer, static_cast<std::uint32_t>(docIds.size()));
  for (auto const docId : docIds) {
    appendLittle(buffer, docId);
  }
  buffer.append(reinterpret_cast<char const*>(codes.data()), codes.size());
  std::uint32_t end = 0;
  for (auto const& slice : storedValues) {
    end += static_cast<std::uint32_t>(slice.byteSize());
    appendLittle(buffer, end);
  }
  for (auto const& slice : storedValues) {
    buffer.append(reinterpret_cast<char const*>(slice.start()),
                  slice.byteSize());
  }
  return value;
}

RocksDBValue RocksDBValue::View(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::View, data);
}

RocksDBValue RocksDBValue::KeyGeneratorValue(VPackSlice data) {
  return RocksDBValue(RocksDBEntryType::KeyGeneratorValue, data);
}

RocksDBValue RocksDBValue::S2Value(S2Point const& p) { return RocksDBValue(p); }

RocksDBValue RocksDBValue::Empty(RocksDBEntryType type) {
  return RocksDBValue(type);
}

RocksDBValue RocksDBValue::LogEntry(replication2::LogEntry const& entry) {
  return RocksDBValue(RocksDBEntryType::LogEntry, entry);
}

LocalDocumentId RocksDBValue::documentId(RocksDBValue const& value) {
  return documentId(value._buffer.data(), value._buffer.size());
}

LocalDocumentId RocksDBValue::documentId(rocksdb::Slice const& slice) {
  return documentId(slice.data(), slice.size());
}

LocalDocumentId RocksDBValue::documentId(std::string_view s) {
  return documentId(s.data(), s.size());
}

bool RocksDBValue::revisionId(rocksdb::Slice const& slice, RevisionId& id) {
  if (slice.size() == sizeof(LocalDocumentId::BaseType) + sizeof(RevisionId)) {
    char const* data = slice.data() + sizeof(LocalDocumentId::BaseType);
    id = RevisionId{rocksutils::uint64FromPersistent(data)};
    return true;
  }
  return false;
}

RevisionId RocksDBValue::revisionId(RocksDBValue const& value) {
  RevisionId id;
  if (revisionId(rocksdb::Slice(value.string()), id)) {
    return id;
  }
  THROW_ARANGO_EXCEPTION_MESSAGE(
      TRI_ERROR_INTERNAL, "Could not extract revisionId from rocksdb::Slice");
}

RevisionId RocksDBValue::revisionId(rocksdb::Slice const& slice) {
  RevisionId id;
  if (revisionId(slice, id)) {
    return id;
  }
  THROW_ARANGO_EXCEPTION_MESSAGE(
      TRI_ERROR_INTERNAL, "Could not extract revisionId from rocksdb::Slice");
}

std::string_view RocksDBValue::vertexId(rocksdb::Slice const& s) {
  return vertexId(s.data(), s.size());
}

VPackSlice RocksDBValue::data(RocksDBValue const& value) {
  return data(value._buffer.data(), value._buffer.size());
}

VPackSlice RocksDBValue::data(rocksdb::Slice const& slice) {
  return data(slice.data(), slice.size());
}

VPackSlice RocksDBValue::data(std::string_view s) {
  return data(s.data(), s.size());
}

VPackSlice RocksDBValue::indexStoredValues(rocksdb::Slice const& slice) {
  TRI_ASSERT(
      VPackSlice(reinterpret_cast<uint8_t const*>(slice.data())).isArray());
  return data(slice.data(), slice.size());
}

VPackSlice RocksDBValue::uniqueIndexStoredValues(rocksdb::Slice const& slice) {
  TRI_ASSERT(VPackSlice(reinterpret_cast<uint8_t const*>(slice.data() +
                                                         sizeof(uint64_t)))
                 .isArray());
  return data(slice.data() + sizeof(uint64_t), slice.size() - sizeof(uint64_t));
}

S2Point RocksDBValue::centroid(rocksdb::Slice const& s) {
  TRI_ASSERT(s.size() == sizeof(double) * 3);
  return S2Point(
      ::intToDouble(uint64FromPersistent(s.data())),
      ::intToDouble(uint64FromPersistent(s.data() + sizeof(uint64_t))),
      ::intToDouble(uint64FromPersistent(s.data() + sizeof(uint64_t) * 2)));
}

RocksDBVectorIndexEntryValue RocksDBValue::vectorIndexEntryValueV1(
    rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.data() != nullptr);
  VPackSlice vpack(reinterpret_cast<uint8_t const*>(slice.data()));
  RocksDBVectorIndexEntryValue result;
  velocypack::deserialize(vpack, result);
  return result;
}

RocksDBVectorIndexEntryValue RocksDBValue::vectorIndexEntryValueV2(
    rocksdb::Slice const& slice, size_t codeSize) {
  TRI_ASSERT(slice.data() != nullptr);
  TRI_ASSERT(slice.size() >= codeSize);

  uint8_t const* data = reinterpret_cast<uint8_t const*>(slice.data());
  size_t storedSize = slice.size() - codeSize;

  RocksDBVectorIndexEntryValue result;
  result.encodedValue.assign(data, data + codeSize);
  velocypack::Buffer<uint8_t> buf;
  buf.append(data + codeSize, storedSize);
  result.storedValues = velocypack::SharedSlice{std::move(buf)};
  return result;
}

ResultT<RocksDBVectorIndexPackedList> RocksDBValue::vectorIndexPackedList(
    rocksdb::Slice const& slice, std::size_t codeSize) {
  auto corrupt = [](std::string_view reason) {
    return Result{TRI_ERROR_INTERNAL,
                  absl::StrCat("corrupt vector index packed list: ", reason)};
  };
  if (slice.size() < kPackedListHeaderSize) {
    return corrupt("value shorter than its header");
  }
  auto const* data = reinterpret_cast<std::uint8_t const*>(slice.data());
  std::uint64_t const count = readLittle32(data);
  std::uint64_t const codesSize = count * codeSize;
  std::uint64_t const docIdsSize = count * sizeof(std::uint64_t);
  if (slice.size() < kPackedListHeaderSize + docIdsSize + codesSize) {
    return corrupt("value shorter than its documents and codes");
  }

  RocksDBVectorIndexPackedList list;
  list.count = static_cast<std::uint32_t>(count);
  std::span<std::uint8_t const> rest{data + kPackedListHeaderSize,
                                     slice.size() - kPackedListHeaderSize};
  list.docIds = rest.first(docIdsSize);
  rest = rest.subspan(docIdsSize);
  list.codes = rest.first(codesSize);
  rest = rest.subspan(codesSize);
  if (rest.empty()) {
    return list;
  }

  std::uint64_t const endsSize = count * sizeof(std::uint32_t);
  if (count == 0 || rest.size() < endsSize) {
    return corrupt("stored values without their offsets");
  }
  list.storedValueEnds = rest.first(endsSize);
  list.storedValues = rest.subspan(endsSize);
  if (readLittle32(list.storedValueEnds.data() + endsSize -
                   sizeof(std::uint32_t)) != list.storedValues.size()) {
    return corrupt("stored values size does not match their offsets");
  }
  return list;
}

replication2::LogTerm RocksDBValue::logTerm(rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.size() >= sizeof(uint64_t));
  return replication2::LogTerm(uint64FromPersistent(slice.data()));
}

replication2::LogPayload RocksDBValue::logPayload(rocksdb::Slice const& slice) {
  TRI_ASSERT(slice.size() >= sizeof(uint64_t));
  auto data = slice.ToStringView();
  data.remove_prefix(sizeof(uint64_t));
  return replication2::LogPayload::createFromSlice(
      VPackSlice(reinterpret_cast<uint8_t const*>(data.data())));
}

RocksDBValue::RocksDBValue(RocksDBEntryType type) : _type(type), _buffer() {}

RocksDBValue::RocksDBValue(RocksDBEntryType type, LocalDocumentId docId,
                           RevisionId revision)
    : _type(type), _buffer() {
  switch (_type) {
    case RocksDBEntryType::UniqueVPackIndexValue:
    case RocksDBEntryType::UniqueMdiIndexValue:
    case RocksDBEntryType::PrimaryIndexValue: {
      if (!revision) {
        _buffer.reserve(sizeof(uint64_t));
        uint64ToPersistent(_buffer, docId.id());  // LocalDocumentId
      } else {
        _buffer.reserve(sizeof(uint64_t) * 2);
        uint64ToPersistent(_buffer, docId.id());  // LocalDocumentId
        rocksutils::uint64ToPersistent(_buffer, revision.id());  // revision
      }
      break;
    }

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_BAD_PARAMETER);
  }
}

RocksDBValue::RocksDBValue(RocksDBEntryType type, LocalDocumentId docId,
                           VPackSlice data)
    : _type(type), _buffer() {
  switch (_type) {
    case RocksDBEntryType::UniqueVPackIndexValue:
    case RocksDBEntryType::UniqueMdiIndexValue: {
      size_t byteSize = static_cast<size_t>(data.byteSize());
      _buffer.reserve(sizeof(uint64_t) + byteSize);
      uint64ToPersistent(_buffer, docId.id());  // LocalDocumentId
      _buffer.append(reinterpret_cast<char const*>(data.begin()), byteSize);
      break;
    }

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_BAD_PARAMETER);
  }
}

RocksDBValue::RocksDBValue(RocksDBEntryType type, VPackSlice data)
    : _type(type), _buffer() {
  switch (_type) {
    case RocksDBEntryType::VPackIndexValue:
    case RocksDBEntryType::MdiIndexValue:
      TRI_ASSERT(data.isArray());
      [[fallthrough]];
    // This can be both object or encoded values
    case RocksDBEntryType::VectorVPackIndexValue:
    case RocksDBEntryType::Database:
    case RocksDBEntryType::Collection:
    case RocksDBEntryType::ReplicatedState:
    case RocksDBEntryType::View:
    case RocksDBEntryType::KeyGeneratorValue:
    case RocksDBEntryType::ReplicationApplierConfig: {
      size_t byteSize = static_cast<size_t>(data.byteSize());
      _buffer.reserve(byteSize);
      _buffer.append(reinterpret_cast<char const*>(data.begin()), byteSize);
      break;
    }

    case RocksDBEntryType::Document:
      TRI_ASSERT(false);  // use for document => get free schellen
      break;

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_BAD_PARAMETER);
  }
}

RocksDBValue::RocksDBValue(RocksDBEntryType type, std::string_view data)
    : _type(type), _buffer() {
  switch (_type) {
    case RocksDBEntryType::EdgeIndexValue: {
      _buffer.reserve(static_cast<size_t>(data.size()));
      _buffer.append(data.data(), data.size());
      break;
    }

    default:
      THROW_ARANGO_EXCEPTION(TRI_ERROR_BAD_PARAMETER);
  }
}

RocksDBValue::RocksDBValue(RocksDBEntryType type,
                           replication2::LogEntry const& entry) {
  TRI_ASSERT(type == RocksDBEntryType::LogEntry);
  _type = type;
  VPackBuilder builder;
  entry.toVelocyPack(builder, replication2::LogEntry::omitLogIndex);
  _buffer.reserve(builder.size());
  _buffer.append(reinterpret_cast<const char*>(builder.data()), builder.size());
}

RocksDBValue::RocksDBValue(S2Point const& p)
    : _type(RocksDBEntryType::GeoIndexValue), _buffer() {
  _buffer.reserve(sizeof(uint64_t) * 3);
  uint64ToPersistent(_buffer, ::doubleToInt(p.x()));
  uint64ToPersistent(_buffer, ::doubleToInt(p.y()));
  uint64ToPersistent(_buffer, ::doubleToInt(p.z()));
}

RocksDBValue::RocksDBValue(char const* codeData, std::size_t codeSize)
    : _type(RocksDBEntryType::VectorVPackIndexValue), _buffer() {
  TRI_ASSERT(codeData != nullptr);
  TRI_ASSERT(codeSize >= 0);
  _buffer.reserve(sizeof(char) * codeSize);
  _buffer.append(codeData, codeSize);
}

LocalDocumentId RocksDBValue::documentId(char const* data, uint64_t size) {
  TRI_ASSERT(data != nullptr && size >= sizeof(LocalDocumentId::BaseType));
  return LocalDocumentId(uint64FromPersistent(data));
}

std::string_view RocksDBValue::vertexId(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size >= sizeof(char));
  return std::string_view(data, size);
}

VPackSlice RocksDBValue::data(char const* data, size_t size) {
  TRI_ASSERT(data != nullptr);
  TRI_ASSERT(size >= sizeof(char));
  return VPackSlice(reinterpret_cast<uint8_t const*>(data));
}
