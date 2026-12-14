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

#include "Basics/ResultT.h"
#include "RocksDBEngine/RocksDBValue.h"
#include "VocBase/Identifiers/LocalDocumentId.h"

#include <rocksdb/slice.h>
#include <velocypack/Slice.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace arangodb::vector {

/// @brief current is empty when the list does not exist yet. storedValue is
/// none for indexes without storedValues.
ResultT<RocksDBValue> addToPackedList(rocksdb::Slice current,
                                      std::size_t codeSize,
                                      LocalDocumentId docId,
                                      std::span<std::uint8_t const> code,
                                      velocypack::Slice storedValue);

/// @brief nullopt when docId is not in the list.
ResultT<std::optional<RocksDBValue>> removeFromPackedList(
    rocksdb::Slice current, std::size_t codeSize, LocalDocumentId docId);

}  // namespace arangodb::vector
