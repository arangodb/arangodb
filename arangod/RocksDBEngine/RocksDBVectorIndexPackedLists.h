////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2025 ArangoDB GmbH, Cologne, Germany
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

#include "Containers/FlatHashMap.h"

#include <faiss/MetricType.h>
#include <faiss/invlists/InvertedLists.h>
#include <rocksdb/slice.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace faiss {
struct IndexIVFRaBitQFastScan;
}

namespace arangodb::vector {

// Prototype packed layout: one value per list under listNumber |
// kPackedListBit, holding [count][count docIds][FastScan code blocks].
inline constexpr std::uint64_t kPackedListBit = std::uint64_t{1} << 62;

std::string makePackedListValue(std::span<std::uint64_t const> docIds,
                                std::span<std::uint8_t const> blockCodes);

// Packs `count` IndexIVFRaBitQ codes into the block layout of `index`.
std::vector<std::uint8_t> packFastScanCodes(
    faiss::IndexIVFRaBitQFastScan const& index,
    std::span<std::uint8_t const> codes, std::size_t count);

// Packed list `value` (empty if absent) with docId and its IndexIVFRaBitQ code
// appended.
std::string appendToPackedListValue(faiss::IndexIVFRaBitQFastScan const& index,
                                    std::string_view value, std::uint64_t docId,
                                    std::span<std::uint8_t const> code);

// Packed list `value` without docId, or nullopt if it does not contain it.
std::optional<std::string> removeFromPackedListValue(
    faiss::IndexIVFRaBitQFastScan const& index, std::string_view value,
    std::uint64_t docId);

// Read-only inverted lists over the packed list values fetched for one query.
struct PackedInvertedLists final : faiss::InvertedLists {
  PackedInvertedLists(std::size_t nlist,
                      std::span<faiss::idx_t const> listNumbers,
                      std::vector<rocksdb::PinnableSlice> values);

  std::size_t list_size(std::size_t listNumber) const override;
  std::uint8_t const* get_codes(std::size_t listNumber) const override;
  faiss::idx_t const* get_ids(std::size_t listNumber) const override;

  size_t add_entries(std::size_t listNumber, std::size_t nEntry,
                     faiss::idx_t const* ids,
                     std::uint8_t const* code) override;
  void update_entries(std::size_t listNumber, std::size_t offset,
                      std::size_t nEntry, faiss::idx_t const* ids,
                      std::uint8_t const* code) override;
  void resize(std::size_t listNumber, std::size_t newSize) override;

  std::size_t nonEmptyLists() const noexcept { return _lists.size(); }
  std::size_t totalEntries() const noexcept { return _totalEntries; }

 private:
  struct List {
    std::size_t count;
    faiss::idx_t const* ids;
    std::uint8_t const* codes;
  };

  std::vector<rocksdb::PinnableSlice> _values;
  containers::FlatHashMap<std::size_t, List> _lists;
  std::size_t _totalEntries{0};
};

}  // namespace arangodb::vector
