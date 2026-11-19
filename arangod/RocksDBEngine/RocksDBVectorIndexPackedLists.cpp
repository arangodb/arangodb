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

#include "RocksDBVectorIndexPackedLists.h"

#include "Assertions/Assert.h"
#include "Basics/Exceptions.h"
#include "Basics/voc-errors.h"

#include <faiss/IndexIVFRaBitQFastScan.h>
#include <faiss/impl/CodePacker.h>
#include <faiss/impl/RaBitQUtils.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace arangodb::vector {

std::string makePackedListValue(std::span<std::uint64_t const> docIds,
                                std::span<std::uint8_t const> blockCodes) {
  std::uint64_t const count = docIds.size();
  std::string value;
  value.reserve(sizeof(count) + docIds.size_bytes() + blockCodes.size_bytes());
  value.append(reinterpret_cast<char const*>(&count), sizeof(count));
  value.append(reinterpret_cast<char const*>(docIds.data()),
               docIds.size_bytes());
  value.append(reinterpret_cast<char const*>(blockCodes.data()),
               blockCodes.size_bytes());
  return value;
}

// Same conversion as faiss' IndexIVFRaBitQFastScan(IndexIVFRaBitQ const&).
std::vector<std::uint8_t> packFastScanCodes(
    faiss::IndexIVFRaBitQFastScan const& index,
    std::span<std::uint8_t const> codes, std::size_t count) {
  auto const codeSize = index.code_size;
  TRI_ASSERT(codes.size() == count * codeSize);
  auto const dimension = static_cast<std::size_t>(index.d);
  auto const bitPatternSize = (dimension + 7) / 8;
  std::unique_ptr<faiss::CodePacker> packer(index.get_CodePacker());
  auto const numBlocks = (count + packer->nvec - 1) / packer->nvec;
  std::vector<std::uint8_t> blocks(numBlocks * packer->block_size, 0);
  std::vector<std::uint8_t> flatCode(codeSize);
  for (std::size_t i = 0; i < count; ++i) {
    auto const* code = codes.data() + i * codeSize;
    std::ranges::fill(flatCode, 0);
    for (std::size_t j = 0; j < dimension; ++j) {
      if ((code[j / 8] >> (j % 8)) & 1) {
        faiss::rabitq_utils::set_bit_fastscan(flatCode.data(), j);
      }
    }
    std::memcpy(flatCode.data() + bitPatternSize, code + bitPatternSize,
                codeSize - bitPatternSize);
    packer->pack_1(flatCode.data(), i, blocks.data());
  }
  return blocks;
}

/// PackedInvertedLists
PackedInvertedLists::PackedInvertedLists(
    std::size_t nlist, std::span<faiss::idx_t const> listNumbers,
    std::vector<rocksdb::PinnableSlice> values)
    : InvertedLists(nlist, InvertedLists::INVALID_CODE_SIZE),
      _values(std::move(values)) {
  TRI_ASSERT(listNumbers.size() == _values.size());
  for (std::size_t i = 0; i < _values.size(); ++i) {
    auto const& value = _values[i];
    if (value.size() < sizeof(std::uint64_t)) {
      continue;
    }
    std::uint64_t count;
    std::memcpy(&count, value.data(), sizeof(count));
    if (count == 0) {
      continue;
    }
    auto const* ids = value.data() + sizeof(count);
    _lists.emplace(static_cast<std::size_t>(listNumbers[i]),
                   List{.count = count,
                        .ids = reinterpret_cast<faiss::idx_t const*>(ids),
                        .codes = reinterpret_cast<std::uint8_t const*>(
                            ids + count * sizeof(faiss::idx_t))});
    _totalEntries += count;
  }
}

std::size_t PackedInvertedLists::list_size(std::size_t listNumber) const {
  auto const it = _lists.find(listNumber);
  return it == _lists.end() ? 0 : it->second.count;
}

std::uint8_t const* PackedInvertedLists::get_codes(
    std::size_t listNumber) const {
  auto const it = _lists.find(listNumber);
  return it == _lists.end() ? nullptr : it->second.codes;
}

faiss::idx_t const* PackedInvertedLists::get_ids(std::size_t listNumber) const {
  auto const it = _lists.find(listNumber);
  return it == _lists.end() ? nullptr : it->second.ids;
}

size_t PackedInvertedLists::add_entries(std::size_t /*listNumber*/,
                                        std::size_t /*nEntry*/,
                                        faiss::idx_t const* /*ids*/,
                                        std::uint8_t const* /*code*/) {
  THROW_ARANGO_EXCEPTION(TRI_ERROR_NOT_IMPLEMENTED);
}

void PackedInvertedLists::update_entries(std::size_t /*listNumber*/,
                                         std::size_t /*offset*/,
                                         std::size_t /*nEntry*/,
                                         faiss::idx_t const* /*ids*/,
                                         std::uint8_t const* /*code*/) {
  THROW_ARANGO_EXCEPTION(TRI_ERROR_NOT_IMPLEMENTED);
}

void PackedInvertedLists::resize(std::size_t /*listNumber*/,
                                 std::size_t /*newSize*/) {
  THROW_ARANGO_EXCEPTION(TRI_ERROR_NOT_IMPLEMENTED);
}

}  // namespace arangodb::vector
