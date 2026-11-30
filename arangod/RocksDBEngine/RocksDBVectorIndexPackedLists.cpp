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

namespace {

// Same conversion as faiss' IndexIVFRaBitQFastScan(IndexIVFRaBitQ const&).
void toFastScanCode(faiss::IndexIVFRaBitQFastScan const& index,
                    std::uint8_t const* code, std::uint8_t* flatCode) {
  auto const codeSize = index.code_size;
  auto const dimension = static_cast<std::size_t>(index.d);
  auto const bitPatternSize = (dimension + 7) / 8;
  std::fill_n(flatCode, codeSize, 0);
  for (std::size_t j = 0; j < dimension; ++j) {
    if ((code[j / 8] >> (j % 8)) & 1) {
      faiss::rabitq_utils::set_bit_fastscan(flatCode, j);
    }
  }
  std::memcpy(flatCode + bitPatternSize, code + bitPatternSize,
              codeSize - bitPatternSize);
}

std::size_t blocksSize(faiss::CodePacker const& packer, std::size_t count) {
  return (count + packer.nvec - 1) / packer.nvec * packer.block_size;
}

struct PackedListView {
  std::uint64_t count;
  std::uint64_t const* docIds;
  std::uint8_t const* blocks;
};

PackedListView parsePackedListValue(std::string_view value) {
  if (value.size() < sizeof(std::uint64_t)) {
    return {.count = 0, .docIds = nullptr, .blocks = nullptr};
  }
  std::uint64_t count;
  std::memcpy(&count, value.data(), sizeof(count));
  auto const* docIds = value.data() + sizeof(count);
  return {.count = count,
          .docIds = reinterpret_cast<std::uint64_t const*>(docIds),
          .blocks = reinterpret_cast<std::uint8_t const*>(
              docIds + count * sizeof(std::uint64_t))};
}

}  // namespace

std::vector<std::uint8_t> packFastScanCodes(
    faiss::IndexIVFRaBitQFastScan const& index,
    std::span<std::uint8_t const> codes, std::size_t count) {
  auto const codeSize = index.code_size;
  TRI_ASSERT(codes.size() == count * codeSize);
  std::unique_ptr<faiss::CodePacker> packer(index.get_CodePacker());
  std::vector<std::uint8_t> blocks(blocksSize(*packer, count), 0);
  std::vector<std::uint8_t> flatCode(codeSize);
  for (std::size_t i = 0; i < count; ++i) {
    toFastScanCode(index, codes.data() + i * codeSize, flatCode.data());
    packer->pack_1(flatCode.data(), i, blocks.data());
  }
  return blocks;
}

std::string appendToPackedListValue(faiss::IndexIVFRaBitQFastScan const& index,
                                    std::string_view value, std::uint64_t docId,
                                    std::span<std::uint8_t const> code) {
  TRI_ASSERT(code.size() == index.code_size);
  std::unique_ptr<faiss::CodePacker> packer(index.get_CodePacker());
  auto const list = parsePackedListValue(value);

  std::vector<std::uint64_t> docIds(list.docIds, list.docIds + list.count);
  docIds.push_back(docId);
  std::vector<std::uint8_t> blocks(blocksSize(*packer, docIds.size()), 0);
  std::copy_n(list.blocks, blocksSize(*packer, list.count), blocks.data());

  std::vector<std::uint8_t> flatCode(index.code_size);
  toFastScanCode(index, code.data(), flatCode.data());
  packer->pack_1(flatCode.data(), list.count, blocks.data());
  return makePackedListValue(docIds, blocks);
}

std::optional<std::string> removeFromPackedListValue(
    faiss::IndexIVFRaBitQFastScan const& index, std::string_view value,
    std::uint64_t docId) {
  std::unique_ptr<faiss::CodePacker> packer(index.get_CodePacker());
  auto const list = parsePackedListValue(value);
  std::vector<std::uint64_t> docIds(list.docIds, list.docIds + list.count);
  auto const it = std::ranges::find(docIds, docId);
  if (it == docIds.end()) {
    return std::nullopt;
  }

  // Move the last entry into the freed slot
  auto const slot = static_cast<std::size_t>(it - docIds.begin());
  auto const last = docIds.size() - 1;
  std::vector<std::uint8_t> blocks(
      list.blocks, list.blocks + blocksSize(*packer, list.count));
  std::vector<std::uint8_t> flatCode(index.code_size);
  if (slot != last) {
    packer->unpack_1(blocks.data(), last, flatCode.data());
    packer->pack_1(flatCode.data(), slot, blocks.data());
    docIds[slot] = docIds[last];
  }
  std::ranges::fill(flatCode, 0);
  packer->pack_1(flatCode.data(), last, blocks.data());
  docIds.pop_back();
  blocks.resize(blocksSize(*packer, docIds.size()));
  return makePackedListValue(docIds, blocks);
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
