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

#include "RocksDBVectorIndexPackedList.h"

#include "Assertions/Assert.h"
#include "Basics/voc-errors.h"

#include <absl/strings/str_cat.h>

#include <algorithm>
#include <string_view>
#include <utility>
#include <vector>

namespace arangodb::vector {

namespace {

ResultT<RocksDBVectorIndexPackedList> decode(rocksdb::Slice current,
                                             std::size_t codeSize) {
  if (current.empty()) {
    return RocksDBVectorIndexPackedList{};
  }
  return RocksDBValue::vectorIndexPackedList(current, codeSize);
}

struct ListData {
  std::vector<std::uint64_t> docIds;
  std::vector<std::uint8_t> codes;
  std::vector<velocypack::Slice> storedValues;
};

ListData copyListData(RocksDBVectorIndexPackedList const& list,
                      std::size_t codeSize) {
  ListData listData;
  listData.docIds.reserve(list.count + 1);
  for (std::size_t i = 0; i < list.count; ++i) {
    listData.docIds.push_back(list.docId(i));
  }
  listData.codes.reserve(list.codes.size() + codeSize);
  listData.codes.assign(list.codes.begin(), list.codes.end());
  if (list.hasStoredValues()) {
    listData.storedValues.reserve(list.count + 1);
    for (std::size_t i = 0; i < list.count; ++i) {
      listData.storedValues.push_back(list.storedValue(i));
    }
  }
  return listData;
}

RocksDBValue encode(ListData const& listData) {
  return RocksDBValue::VectorIndexPackedList(listData.docIds, listData.codes,
                                             listData.storedValues);
}

}  // namespace

ResultT<RocksDBValue> addToPackedList(rocksdb::Slice current,
                                      std::size_t codeSize,
                                      LocalDocumentId docId,
                                      std::span<std::uint8_t const> code,
                                      velocypack::Slice storedValue) {
  TRI_ASSERT(code.size() == codeSize);
  auto list = decode(current, codeSize);
  if (list.fail()) {
    return std::move(list).result();
  }
  bool const withStoredValues = !storedValue.isNone();
  if (list->count > 0 && list->hasStoredValues() != withStoredValues) {
    return Result{TRI_ERROR_INTERNAL,
                  "corrupt vector index packed list: entries disagree on "
                  "having stored values"};
  }

  auto listData = copyListData(*list, codeSize);
  listData.docIds.push_back(docId.id());
  listData.codes.insert(listData.codes.end(), code.begin(), code.end());
  if (withStoredValues) {
    listData.storedValues.push_back(storedValue);
  }
  return encode(listData);
}

ResultT<std::optional<RocksDBValue>> removeFromPackedList(
    rocksdb::Slice current, std::size_t codeSize, LocalDocumentId docId) {
  auto list = decode(current, codeSize);
  if (list.fail()) {
    return std::move(list).result();
  }

  std::size_t slot = 0;
  while (slot < list->count && list->docId(slot) != docId.id()) {
    ++slot;
  }
  if (slot == list->count) {
    return std::optional<RocksDBValue>{};
  }

  auto listData = copyListData(*list, codeSize);
  std::size_t const last = list->count - 1;
  if (slot != last) {
    listData.docIds[slot] = listData.docIds[last];
    std::copy_n(listData.codes.begin() + last * codeSize, codeSize,
                listData.codes.begin() + slot * codeSize);
    if (list->hasStoredValues()) {
      listData.storedValues[slot] = listData.storedValues[last];
    }
  }
  listData.docIds.pop_back();
  listData.codes.resize(last * codeSize);
  if (list->hasStoredValues()) {
    listData.storedValues.pop_back();
  }
  return std::optional<RocksDBValue>{encode(listData)};
}

}  // namespace arangodb::vector
