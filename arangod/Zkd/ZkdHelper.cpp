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
#include "ZkdHelper.h"

#include "Basics/application-exit.h"
#include "Basics/ScopeGuard.h"
#include "Basics/debugging.h"
#include "Containers/SmallVector.h"
#include "Logger/LogMacros.h"

#include <absl/strings/str_cat.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <numeric>
#include <optional>

using namespace arangodb;
using namespace arangodb::zkd;

namespace {
#ifdef USE_FAST_DOUBLE_MEMCMP_ENCODING
auto encode_double_to_fast_memcmp_format(double const x) -> uint64_t {
  static_assert(sizeof(double) == sizeof(uint64_t),
                "size of double and uint64_t do not match");
  // This was taken from
  // https://yizhang82.dev/sorting-structured-data-2
  uint64_t encoded;
  std::memcpy(&encoded, &x, sizeof(encoded));
  // hex 0x8000000000000000 is a 1 bit and 63 zeros
  uint64_t constexpr SIGN_BIT_MASK = 0x8000000000000000;

  // we want to have the zero pretty much in the middle of our bit-encoded
  // distribution -0.0 and +0.0 would end up at different places so we convert
  // -0.0 to +0.0
  if (encoded == SIGN_BIT_MASK) {
    encoded = 0;
  }

  // negative numbers should also be "lower" and positive numbers should be
  // "higher"
  if ((encoded & SIGN_BIT_MASK) > 0) {
    // sign bit is set so we detected a negative number, we have to flip the
    // sign bit and negate everything else by doing this we ensure that the
    // smaller numbers are farther away from zero
    encoded = ~encoded;
  } else {
    // positive numbers are already in the expected order so we only flip the
    // sign-bit to make them bigger than negative numbers
    encoded = encoded | SIGN_BIT_MASK;
  }
  return encoded;
}

std::array<std::byte, 8> uint64_to_big_endian_byte_array(uint64_t const v) {
  std::array<std::byte, 8> arr;
  arr[7] = static_cast<std::byte>(v & 0xff);
  arr[6] = static_cast<std::byte>((v >> 8) & 0xff);
  arr[3] = static_cast<std::byte>((v >> 32) & 0xff);
  arr[5] = static_cast<std::byte>((v >> 16) & 0xff);
  arr[4] = static_cast<std::byte>((v >> 24) & 0xff);
  arr[2] = static_cast<std::byte>((v >> 40) & 0xff);
  arr[1] = static_cast<std::byte>((v >> 48) & 0xff);
  arr[0] = static_cast<std::byte>((v >> 56) & 0xff);
  return arr;
}
#endif  // USE_FAST_DOUBLE_MEMCMP_ENCODING
}  // anonymous namespace

zkd::byte_string zkd::operator""_bs(const char* const str, std::size_t len) {
  using namespace std::string_literals;

  std::string normalizedInput{};
  normalizedInput.reserve(len);
  for (char const* p = str; *p != '\0'; ++p) {
    switch (*p) {
      case '0':
      case '1':
        normalizedInput += *p;
        break;
      case ' ':
      case '\'':
        // skip whitespace and single quotes
        break;
      default:
        throw std::invalid_argument{"Unexpected character "s + *p +
                                    " in byte string: " + str};
    }
  }

  if (normalizedInput.empty()) {
    throw std::invalid_argument{"Empty byte string"};
  }

  auto result = byte_string{};

  char const* p = normalizedInput.c_str();
  for (auto bitIdx = 0; *p != '\0'; bitIdx = 0) {
    result += std::byte{0};
    for (; *p != '\0' && bitIdx < 8; ++bitIdx) {
      switch (*p) {
        case '0':
          break;
        case '1': {
          auto const bitPos = 7 - bitIdx;
          result.back() |= (std::byte{1} << bitPos);
          break;
        }
        default:
          throw std::invalid_argument{"Unexpected character "s + *p +
                                      " in byte string: " + str};
      }

      ++p;
      // skip whitespace and single quotes
      while (*p == ' ' || *p == '\'') {
        ++p;
      }
    }
  }

  return result;
}

zkd::byte_string zkd::operator""_bss(const char* str, std::size_t len) {
  return byte_string{reinterpret_cast<const std::byte*>(str), len};
}

zkd::BitReader::BitReader(zkd::BitReader::iterator begin,
                          zkd::BitReader::iterator end)
    : _current(begin), _end(end) {}

auto zkd::BitReader::next() -> std::optional<zkd::Bit> {
  if (_nibble >= 8) {
    if (_current == _end) {
      return std::nullopt;
    }
    _value = *_current;
    _nibble = 0;
    ++_current;
  }

  auto flag = std::byte{1u} << (7u - _nibble);
  auto bit = (_value & flag) != std::byte{0} ? Bit::ONE : Bit::ZERO;
  _nibble += 1;
  return bit;
}

auto zkd::BitReader::read_big_endian_bits(unsigned bits) -> uint64_t {
  uint64_t result = 0;
  for (size_t i = 0; i < bits; i++) {
    uint64_t bit = uint64_t{1} << (bits - i - 1);
    if (next_or_zero() == Bit::ONE) {
      result |= bit;
    }
  }
  return result;
}

zkd::ByteReader::ByteReader(iterator begin, iterator end)
    : _current(begin), _end(end) {}

auto zkd::ByteReader::next() -> std::optional<std::byte> {
  if (_current == _end) {
    return std::nullopt;
  }
  return *(_current++);
}

void zkd::BitWriter::append(Bit bit) {
  if (bit == Bit::ONE) {
    _value |= std::byte{1} << (7U - _nibble);
  }
  _nibble += 1;
  if (_nibble == 8) {
    _buffer.push_back(_value);
    _value = std::byte{0};
    _nibble = 0;
  }
}

void zkd::BitWriter::write_big_endian_bits(uint64_t v, unsigned bits) {
  for (size_t i = 0; i < bits; i++) {
    auto b = (v & (uint64_t{1} << (bits - i - 1))) == 0 ? Bit::ZERO : Bit::ONE;
    append(b);
  }
}

auto zkd::BitWriter::str() && -> zkd::byte_string {
  if (_nibble > 0) {
    _buffer.push_back(_value);
  }
  _nibble = 0;
  _value = std::byte{0};
  return std::move(_buffer);
}

void zkd::BitWriter::reserve(std::size_t amount) { _buffer.reserve(amount); }

zkd::RandomBitReader::RandomBitReader(byte_string_view ref) : _ref(ref) {}

auto zkd::RandomBitReader::getBit(std::size_t index) const -> Bit {
  auto byte = index / 8;
  auto nibble = index % 8;

  if (byte >= _ref.size()) {
    return Bit::ZERO;
  }

  auto b = (_ref[byte] >> (7 - nibble)) & 1_b;
  return b != 0_b ? Bit::ONE : Bit::ZERO;
}

auto zkd::RandomBitReader::bits() const -> std::size_t {
  return 8 * _ref.size();
}

zkd::RandomBitManipulator::RandomBitManipulator(byte_string& ref) : _ref(ref) {}

auto zkd::RandomBitManipulator::getBit(std::size_t index) const -> Bit {
  auto byte = index / 8;
  auto nibble = index % 8;

  if (byte >= _ref.size()) {
    return Bit::ZERO;
  }

  auto b = _ref[byte] & (1_b << (7 - nibble));
  return b != 0_b ? Bit::ONE : Bit::ZERO;
}

auto zkd::RandomBitManipulator::setBit(std::size_t index, Bit value) -> void {
  auto byte = index / 8;
  auto nibble = index % 8;

  if (byte >= _ref.size()) {
    _ref.resize(byte + 1);
  }
  auto bit = 1_b << (7 - nibble);
  if (value == Bit::ONE) {
    _ref[byte] |= bit;
  } else {
    _ref[byte] &= ~bit;
  }
}

auto zkd::RandomBitManipulator::bits() const -> std::size_t {
  return 8 * _ref.size();
}

auto zkd::interleave(std::vector<zkd::byte_string> const& vec)
    -> zkd::byte_string {
  std::size_t max_size = 0;
  std::vector<BitReader> reader;
  reader.reserve(vec.size());

  for (auto const& str : vec) {
    if (str.size() > max_size) {
      max_size = str.size();
    }
    reader.emplace_back(str);
  }

  BitWriter bitWriter;
  bitWriter.reserve(vec.size() * max_size);

  for (size_t i = 0; i < 8 * max_size; i++) {
    for (auto& it : reader) {
      auto b = it.next();
      bitWriter.append(b.value_or(Bit::ZERO));
    }
  }

  return std::move(bitWriter).str();
}

auto zkd::transpose(byte_string_view bs, std::size_t dimensions)
    -> std::vector<zkd::byte_string> {
  assert(dimensions > 0);
  BitReader reader(bs);
  std::vector<BitWriter> writer;
  writer.resize(dimensions);

  while (true) {
    for (auto& w : writer) {
      auto b = reader.next();
      if (!b.has_value()) {
        goto break_loops;
      }
      w.append(b.value());
    }
  }
break_loops:

  std::vector<zkd::byte_string> result;
  std::transform(writer.begin(), writer.end(), std::back_inserter(result),
                 [](auto& bs) { return std::move(bs).str(); });
  return result;
}

auto zkd::compareWithBox(byte_string_view cur, byte_string_view min,
                         byte_string_view max, std::size_t dimensions)
    -> std::vector<CompareResult> {
  if (dimensions == 0) {
    auto msg = std::string{"dimensions argument to "};
    msg += __func__;
    msg += " must be greater than zero.";
    throw std::invalid_argument{msg};
  }
  std::vector<CompareResult> result;
  result.resize(dimensions);
  QueryBox{min, max, dimensions}.compare(cur, result);
  return result;
}

auto zkd::testInBox(byte_string_view cur, byte_string_view min,
                    byte_string_view max, std::size_t dimensions) -> bool {
  if (dimensions == 0) {
    auto msg = absl::StrCat("dimensions argument to ", __func__,
                            " must be greater than zero.");
    throw std::invalid_argument{msg};
  }
  return QueryBox{min, max, dimensions}.contains(cur);
}

auto zkd::getNextZValue(byte_string_view cur, byte_string_view min,
                        byte_string_view max,
                        std::vector<CompareResult>& cmpResult)
    -> std::optional<byte_string> {
  auto result = byte_string{};
  if (!QueryBox{min, max, cmpResult.size()}.nextZValue(cur, cmpResult,
                                                        result)) {
    return std::nullopt;
  }
  return result;
}

namespace {
constexpr std::size_t kWordBits = 64;
constexpr std::size_t kWordBytes = sizeof(std::uint64_t);

auto numWords(std::size_t bytes) noexcept -> std::size_t {
  return (bytes + kWordBytes - 1) / kWordBytes;
}

// Reads word `word` of `s`: bytes 8*word .. 8*word+7, the first byte in the
// most significant position, so that comparing words as integers compares
// the bytes in memcmp order. Bytes beyond the end of `s` read as zero, which
// matches how the bit-by-bit code treats positions past the end of a value.
auto loadWord(zkd::byte_string_view s, std::size_t word) noexcept
    -> std::uint64_t {
  std::array<std::byte, kWordBytes> buffer{};
  std::size_t const offset = word * kWordBytes;
  // A copy of constant length compiles to a single load; only the last,
  // partial word needs the variable-length copy.
  if (offset + kWordBytes <= s.size()) {
    std::memcpy(buffer.data(), s.data() + offset, kWordBytes);
  } else if (offset < s.size()) {
    std::memcpy(buffer.data(), s.data() + offset, s.size() - offset);
  }
  auto value = std::bit_cast<std::uint64_t>(buffer);
  if constexpr (std::endian::native == std::endian::little) {
    value = std::byteswap(value);
  }
  return value;
}

// Inverse of loadWord: writes word `word` back into `s`, dropping bytes that
// lie beyond s.size() (the zero padding loadWord added).
void storeWord(zkd::byte_string& s, std::size_t word,
               std::uint64_t value) noexcept {
  std::size_t const offset = word * kWordBytes;
  if (offset >= s.size()) {
    return;
  }
  if constexpr (std::endian::native == std::endian::little) {
    value = std::byteswap(value);
  }
  auto const buffer = std::bit_cast<std::array<std::byte, kWordBytes>>(value);
  if (offset + kWordBytes <= s.size()) {
    std::memcpy(s.data() + offset, buffer.data(), kWordBytes);
  } else {
    std::memcpy(s.data() + offset, buffer.data(), s.size() - offset);
  }
}

// The word bit holding in-word position `i`. Position 0 is the most
// significant bit, matching the big-endian load in loadWord.
constexpr auto wordBit(std::size_t i) noexcept -> std::uint64_t {
  return std::uint64_t{1} << (kWordBits - 1 - i);
}

// Bits of word `word` at z-value bit positions greater than `pos`, i.e.
// later in the z-value. If `pos` lies in this word at in-word offset `o`,
// those are the bits below wordBit(o): wordBit(o) - 1. If `pos` lies before
// this word, every bit is later; if it lies after it (or is the word's last
// bit), none is.
constexpr auto greaterMask(std::size_t word, std::size_t pos) noexcept
    -> std::uint64_t {
  std::size_t const first = word * kWordBits;
  if (pos < first) {
    return ~std::uint64_t{0};
  }
  std::size_t const offset = pos - first;
  if (offset >= kWordBits - 1) {
    return 0;
  }
  return wordBit(offset) - 1;
}

// Bits of word `word` at z-value bit positions greater than or equal to `pos`.
constexpr auto greaterEqualMask(std::size_t word, std::size_t pos) noexcept
    -> std::uint64_t {
  return pos == 0 ? ~std::uint64_t{0} : greaterMask(word, pos - 1);
}
}  // namespace

zkd::QueryBox::QueryBox(byte_string_view min, byte_string_view max,
                        std::size_t dimensions)
    : _dimensions(dimensions),
      _maskPeriod(dimensions / std::gcd(dimensions, kWordBits)) {
  if (dimensions == 0) {
    throw std::invalid_argument{
        "dimensions argument to QueryBox must be greater than zero."};
  }
  auto const words = numWords(std::max(min.size(), max.size()));
  _min.reserve(words);
  _max.reserve(words);
  for (std::size_t w = 0; w < words; ++w) {
    _min.push_back(loadWord(min, w));
    _max.push_back(loadWord(max, w));
  }
  // In-word position i of word w is z-value position p = w * 64 + i, which
  // belongs to dimension p % dimensions. As (w * 64) % dimensions repeats
  // with period dimensions / gcd(dimensions, 64), _maskPeriod rows cover all
  // words. For 3 dimensions the period is 3, and row 0 is 100100..1,
  // 010010..0, 001001..0 (most significant bit first); rows 1 and 2 are the
  // same masks in rotated order.
  _dimMasks.assign(_maskPeriod * dimensions, 0);
  for (std::size_t row = 0; row < _maskPeriod; ++row) {
    for (std::size_t i = 0; i < kWordBits; ++i) {
      _dimMasks[row * dimensions + (row * kWordBits + i) % dimensions] |=
          wordBit(i);
    }
  }
}

auto zkd::QueryBox::dimMasks(std::size_t word) const noexcept
    -> std::span<std::uint64_t const> {
  return std::span{_dimMasks}.subspan((word % _maskPeriod) * _dimensions,
                                      _dimensions);
}

auto zkd::QueryBox::minWord(std::size_t word) const noexcept -> std::uint64_t {
  return word < _min.size() ? _min[word] : 0;
}

auto zkd::QueryBox::maxWord(std::size_t word) const noexcept -> std::uint64_t {
  return word < _max.size() ? _max[word] : 0;
}

// cur is inside the box iff, in every dimension, it is not below min and not
// above max. Each of these 2 * dims comparisons is decided by the first
// position of the dimension at which cur differs from the bound (equal
// values pass). The words are visited in order, so the first word in which a
// comparison sees a difference contains its deciding bit; after that the
// comparison is closed and later words are ignored for it.
auto zkd::QueryBox::contains(byte_string_view cur) const -> bool {
  constexpr std::uint8_t kLowerOpen = 1;
  constexpr std::uint8_t kUpperOpen = 2;
  containers::SmallVector<std::uint8_t, 32> open(_dimensions,
                                                 kLowerOpen | kUpperOpen);
  std::size_t undecided = 2 * _dimensions;

  auto const words = std::max(numWords(cur.size()), _min.size());
  for (std::size_t w = 0; w < words; ++w) {
    auto const value = loadWord(cur, w);
    // A set bit in diffMin / diffMax marks a position where cur differs from
    // min / max. A word equal to both bounds decides nothing.
    auto const diffMin = value ^ minWord(w);
    auto const diffMax = value ^ maxWord(w);
    if ((diffMin | diffMax) == 0) {
      continue;
    }
    auto const masks = dimMasks(w);
    for (std::size_t dim = 0; dim < masks.size(); ++dim) {
      auto const mask = masks[dim];
      // diff & mask keeps the differences in this dimension. bit_floor keeps
      // only the most significant of them, i.e. the earliest differing
      // position, and cur's bit there tells which value is larger: a 0 in
      // cur means cur < min, a 1 means cur > max.
      if (auto const diff = diffMin & mask;
          diff != 0 && (open[dim] & kLowerOpen) != 0) {
        if ((value & std::bit_floor(diff)) == 0) {
          return false;  // cur < min
        }
        open[dim] &= ~kLowerOpen;
        if (--undecided == 0) {
          return true;
        }
      }
      if (auto const diff = diffMax & mask;
          diff != 0 && (open[dim] & kUpperOpen) != 0) {
        if ((value & std::bit_floor(diff)) != 0) {
          return false;  // cur > max
        }
        open[dim] &= ~kUpperOpen;
        if (--undecided == 0) {
          return true;
        }
      }
    }
  }
  return true;
}

// Works in two passes. The first pass finds, for each dimension, the first
// position where cur differs from min and the first where it differs from
// max, a word at a time, using countl_zero to get the earliest differing
// position within a word. The second pass turns these two "events" into the
// CompareResult the bit-by-bit compareWithBox produces: it walks the bits in
// order and stops at the first one that puts cur outside the box, so an
// event after that is not recorded.
void zkd::QueryBox::compare(byte_string_view cur,
                            std::vector<CompareResult>& result) const {
  TRI_ASSERT(result.size() == _dimensions);
  std::fill(result.begin(), result.end(), CompareResult{});

  constexpr auto kNone = std::numeric_limits<std::size_t>::max();
  // first bit position in which cur differs from min / max, and the bit of
  // cur at that position
  struct FirstDifference {
    std::size_t minPos = kNone;
    std::size_t maxPos = kNone;
    bool curBitAtMinPos = false;
    bool curBitAtMaxPos = false;
    bool done = false;
  };
  containers::SmallVector<FirstDifference, 32> first(_dimensions);
  std::size_t undecided = _dimensions;

  auto const words = std::max(numWords(cur.size()), _min.size());
  for (std::size_t w = 0; w < words && undecided > 0; ++w) {
    auto const value = loadWord(cur, w);
    auto const diffMin = value ^ minWord(w);
    auto const diffMax = value ^ maxWord(w);
    if ((diffMin | diffMax) == 0) {
      continue;
    }
    auto const masks = dimMasks(w);
    for (std::size_t dim = 0; dim < masks.size(); ++dim) {
      auto& f = first[dim];
      if (f.done) {
        continue;
      }
      auto const mask = masks[dim];
      // countl_zero of the masked difference is the in-word position of the
      // earliest differing bit of this dimension in this word.
      if (auto const diff = diffMin & mask; diff != 0 && f.minPos == kNone) {
        auto const i = static_cast<std::size_t>(std::countl_zero(diff));
        f.minPos = w * kWordBits + i;
        f.curBitAtMinPos = (value & wordBit(i)) != 0;
      }
      if (auto const diff = diffMax & mask; diff != 0 && f.maxPos == kNone) {
        auto const i = static_cast<std::size_t>(std::countl_zero(diff));
        f.maxPos = w * kWordBits + i;
        f.curBitAtMaxPos = (value & wordBit(i)) != 0;
      }
      // Once cur is outside the box in this dimension, or above min and
      // below max, later bits do not change the result. Both differences
      // inside one word are found before this check, so a tie in position
      // is never missed.
      bool const outside = (f.minPos != kNone && !f.curBitAtMinPos) ||
                           (f.maxPos != kNone && f.curBitAtMaxPos);
      if (outside || (f.minPos != kNone && f.maxPos != kNone)) {
        f.done = true;
        --undecided;
      }
    }
  }

  for (std::size_t dim = 0; dim < _dimensions; ++dim) {
    auto const& f = first[dim];
    auto& r = result[dim];
    // At its first difference from min, cur has a 0 (below min: it leaves
    // the box) or a 1 (strictly above min from this step on). Likewise for
    // max with the roles of 0 and 1 swapped.
    auto const applyMin = [&] {
      auto const step = f.minPos / _dimensions;
      if (!f.curBitAtMinPos) {
        r.outStep = step;
        r.flag = -1;
      } else {
        r.saveMin = step;
      }
    };
    auto const applyMax = [&] {
      auto const step = f.maxPos / _dimensions;
      if (f.curBitAtMaxPos) {
        r.outStep = step;
        r.flag = 1;
      } else {
        r.saveMax = step;
      }
    };
    // Process both events in bit order. Events at the same bit position are
    // both applied, as their outcomes cannot conflict: cur can only differ
    // from both bounds at one position if min and max have the same bit
    // there, so cur is either above both (above min, outside above max) or
    // below both (outside below min, below max). The later event only counts
    // if the earlier one left cur inside the box.
    if (f.minPos == kNone && f.maxPos == kNone) {
      continue;
    } else if (f.minPos == f.maxPos) {
      applyMin();
      applyMax();
    } else if (f.minPos < f.maxPos) {
      applyMin();
      if (r.flag == 0 && f.maxPos != kNone) {
        applyMax();
      }
    } else {
      applyMax();
      if (r.flag == 0 && f.minPos != kNone) {
        applyMin();
      }
    }
  }
}

// Finds the latest position before changeBP where cur has a 0 bit in a
// dimension whose upper bound is not at risk, i.e. where cur is already
// strictly below max in that dimension at that step or earlier. Setting that
// bit to 1 keeps the dimension at most max, and the latest such position
// gives the smallest increase.
//
// Per word: `allowed` collects, for every dimension that is below max from
// bit position dims * saveMax + dim on, its bits from that position on. The
// candidates are cur's 0 bits among them before changeBP. The latest
// candidate is the least significant set bit, found with countr_zero. Words
// are scanned from changeBP's word backwards, so the first word with a
// candidate holds the answer.
auto zkd::QueryBox::findRaisablePosition(
    byte_string_view cur, std::vector<CompareResult> const& cmpResult,
    std::size_t changeBP) const -> std::optional<std::size_t> {
  auto const dims = _dimensions;
  for (std::size_t w = changeBP / kWordBits + 1; w-- > 0;) {
    auto const masks = dimMasks(w);
    std::uint64_t allowed = 0;
    for (std::size_t dim = 0; dim < dims; ++dim) {
      auto const saveMax = cmpResult[dim].saveMax;
      if (saveMax != CompareResult::max) {
        allowed |= masks[dim] & greaterEqualMask(w, dims * saveMax + dim);
      }
    }
    auto const candidates =
        ~loadWord(cur, w) & allowed & ~greaterEqualMask(w, changeBP);
    if (candidates != 0) {
      auto const i = kWordBits - 1 -
                     static_cast<std::size_t>(std::countr_zero(candidates));
      return w * kWordBits + i;
    }
  }
  return std::nullopt;
}

// BIGMIN, the next z-value inside the box after a value outside of it
// (Tropf and Herzog, 1981). With changeBP the position where cur first
// leaves the box over all dimensions, the result keeps cur's bits before
// changeBP, sets a bit at changeBP (or, if cur is above max there, at the
// latest earlier position where that is allowed), and fills the bits after
// it with the smallest values that keep every dimension at least min.
auto zkd::QueryBox::nextZValue(byte_string_view cur,
                               std::vector<CompareResult>& cmpResult,
                               byte_string& result) const -> bool {
  auto const dims = _dimensions;
  TRI_ASSERT(cmpResult.size() == dims);

  auto minOutstepIter = std::min_element(cmpResult.begin(), cmpResult.end(),
                                         [&](auto const& a, auto const& b) {
                                           if (a.flag == 0) {
                                             return false;
                                           }
                                           if (b.flag == 0) {
                                             return true;
                                           }
                                           return a.outStep < b.outStep;
                                         });
  TRI_ASSERT(minOutstepIter->flag != 0);
  auto const d =
      static_cast<std::size_t>(std::distance(cmpResult.begin(), minOutstepIter));

  std::size_t changeBP = dims * minOutstepIter->outStep + d;

  // If cur is below min at changeBP, cur has a 0 there and min a 1: setting
  // it moves that dimension up towards min. If cur is above max there, no
  // value with cur's bits before changeBP is inside the box, so the change
  // has to happen at an earlier position.
  if (minOutstepIter->flag > 0) {
    auto const position = findRaisablePosition(cur, cmpResult, changeBP);
    if (!position) {
      return false;
    }
    changeBP = *position;
    // that dimension is now strictly above its old value, hence above min
    // from this step on, and no longer outside the box
    auto& cmpRes = cmpResult[changeBP % dims];
    cmpRes.saveMin = changeBP / dims;
    cmpRes.flag = 0;
  }

  auto const resultSize = std::max(cur.size(), changeBP / 8 + 1);
  result.assign(cur.begin(), cur.end());
  result.resize(resultSize, std::byte{0});
  TRI_ASSERT((result[changeBP / 8] & (std::byte{0x80} >> (changeBP % 8))) ==
             std::byte{0});
  result[changeBP / 8] |= std::byte{0x80} >> (changeBP % 8);

  // For every dimension, decide what happens to its bits after changeBP.
  // A dimension that is strictly above min at or before changeBP stays above
  // min whatever follows, so its later bits become zero, the smallest value.
  // Any other dimension that is not below min equals min up to changeBP, so
  // its later bits are copied from min. A dimension below min takes all its
  // bits from min, the smallest value it can have inside the box.
  enum class Fill : std::uint8_t { kZeroAfter, kMinAfter, kMinAll };
  containers::SmallVector<Fill, 32> fill(dims);
  for (std::size_t dim = 0; dim < dims; ++dim) {
    auto const& cmpRes = cmpResult[dim];
    if (cmpRes.flag >= 0) {
      // An unset saveMin is CompareResult::max; dims * max + dim then wraps
      // around to 2^64 - (dims - dim), which is larger than any position,
      // so the dimension copies its later bits from min as it should.
      auto const bp = dims * cmpRes.saveMin + dim;
      fill[dim] = changeBP >= bp ? Fill::kZeroAfter : Fill::kMinAfter;
    } else {
      fill[dim] = Fill::kMinAll;
    }
  }

  // Apply the fill rules a word at a time: collect the bits to clear in
  // `zero` and the bits to take from min in `fromMin`, then blend the word
  // in one step.
  auto const words = numWords(resultSize);
  for (std::size_t w = 0; w < words; ++w) {
    auto const after = greaterMask(w, changeBP);
    auto const masks = dimMasks(w);
    std::uint64_t zero = 0;
    std::uint64_t fromMin = 0;
    for (std::size_t dim = 0; dim < dims; ++dim) {
      auto const mask = masks[dim];
      switch (fill[dim]) {
        case Fill::kZeroAfter:
          zero |= mask & after;
          break;
        case Fill::kMinAfter:
          fromMin |= mask & after;
          break;
        case Fill::kMinAll:
          fromMin |= mask;
          break;
      }
    }
    if ((zero | fromMin) == 0) {
      continue;
    }
    auto value = loadWord(result, w);
    value = (value & ~(zero | fromMin)) | (minWord(w) & fromMin);
    storeWord(result, w, value);
  }

  return true;
}

template<typename T>
auto zkd::to_byte_string_fixed_length(T v) -> zkd::byte_string {
  byte_string result;
  static_assert(std::is_integral_v<T>);
  static_assert(sizeof(T) == 8, "T must be 8 bytes for the bitshift below.");
  if constexpr (std::is_unsigned_v<T>) {
    result.reserve(sizeof(T));
    for (size_t i = 0; i < sizeof(T); i++) {
      uint8_t b = 0xff & (v >> (56 - 8 * i));
      result.push_back(std::byte{b});
    }
  } else {
    // we have to add a <positive?> byte
    result.reserve(sizeof(T) + 1);
    if (v < 0) {
      result.push_back(0_b);
    } else {
      result.push_back(0xff_b);
    }
    for (size_t i = 0; i < sizeof(T); i++) {
      uint8_t b = 0xff & (v >> (56 - 8 * i));
      result.push_back(std::byte{b});
    }
  }
  return result;
}

template auto zkd::to_byte_string_fixed_length<uint64_t>(uint64_t)
    -> zkd::byte_string;
template auto zkd::to_byte_string_fixed_length<int64_t>(int64_t)
    -> zkd::byte_string;

inline constexpr auto fp_infinity_expo_biased = (1u << 11) - 1;
inline constexpr auto fp_denorm_expo_biased = 0;
inline constexpr auto fp_min_expo_biased =
    std::numeric_limits<double>::min_exponent - 1;

auto zkd::destruct_double(double x) -> floating_point {
  TRI_ASSERT(!std::isnan(x));

  bool positive = true;
  int exp = 0;
  double base = frexp(x, &exp);

  // handle negative values
  if (base < 0) {
    positive = false;
    base = -base;
  }

  if (std::isinf(base)) {
    // deal with +- infinity
    return {positive, fp_infinity_expo_biased, 0};
  }

  auto int_base = uint64_t((uint64_t{1} << 53) * base);

  if (exp < std::numeric_limits<double>::min_exponent) {
    // handle denormalized case
    auto divide_by = std::numeric_limits<double>::min_exponent - exp;

    exp = fp_denorm_expo_biased;

    int_base >>= divide_by;
    return {positive, fp_denorm_expo_biased, int_base};
  } else {
    // TRI_ASSERT(int_base & (uint64_t{1} << 53));
    uint64_t biased_exp = exp - fp_min_expo_biased;
    if (int_base == 0) {
      // handle zero case, assign smallest exponent
      biased_exp = 0;
    }

    return {positive, biased_exp, int_base};
  }
}

auto zkd::construct_double(floating_point const& fp) -> double {
  if (fp.exp == fp_infinity_expo_biased) {
    // first handle infinity
    auto base = std::numeric_limits<double>::infinity();
    return fp.positive ? base : -base;
  }

  uint64_t int_base = fp.base;

  int exp = int(fp.exp) + fp_min_expo_biased;

  if (fp.exp != fp_denorm_expo_biased) {
    int_base |= uint64_t{1} << 52;
  } else {
    exp = std::numeric_limits<double>::min_exponent;
  }

  double base = (double)int_base / double(uint64_t{1} << 53);

  if (!fp.positive) {
    base = -base;
  }
  return std::ldexp(base, exp);
}

std::ostream& zkd::operator<<(std::ostream& os,
                              struct floating_point const& fp) {
  os << (fp.positive ? "p" : "n") << fp.exp << "E" << fp.base;
  return os;
}

template<>
void zkd::into_bit_writer_fixed_length<double>(BitWriter& bw, double x) {
  auto [p, exp, base] = destruct_double(x);

  bw.append(p ? Bit::ONE : Bit::ZERO);

  if (!p) {
    exp ^= (uint64_t{1} << 11) - 1;
    base ^= (uint64_t{1} << 52) - 1;
  }

  bw.write_big_endian_bits(exp, 11);
  bw.write_big_endian_bits(base, 52);
}

auto zkd::into_zero_leading_fixed_length_byte_string(double const x)
    -> byte_string {
#ifdef USE_FAST_DOUBLE_MEMCMP_ENCODING
  return into_zero_leading_fixed_length_byte_string_fast(x);
#else
  return into_zero_leading_fixed_length_byte_string_slow(x);
#endif  // USE_FAST_DOUBLE_MEMCMP_ENCODING
}

auto zkd::into_zero_leading_fixed_length_byte_string_slow(double const x)
    -> byte_string {
  zkd::BitWriter bw;
  bw.append(zkd::Bit::ZERO);  // add zero bit for `not infinity`
  zkd::into_bit_writer_fixed_length(bw, x);
  return std::move(bw).str();
}

template<>
auto zkd::to_byte_string_fixed_length<double>(double x) -> byte_string {
#ifdef USE_FAST_DOUBLE_MEMCMP_ENCODING
  return double_to_byte_string_fixed_length_fast(x);
#else
  return double_to_byte_string_fixed_length_slow(x);
#endif  // USE_FAST_DOUBLE_MEMCMP_ENCODING
}

auto zkd::double_to_byte_string_fixed_length_slow(double const x)
    -> zkd::byte_string {
  BitWriter bw;
  zkd::into_bit_writer_fixed_length(bw, x);
  return std::move(bw).str();
}

auto zkd::into_zero_leading_fixed_length_byte_string_fast(double const x)
    -> byte_string {
#ifdef USE_FAST_DOUBLE_MEMCMP_ENCODING
  uint64_t const encoded = encode_double_to_fast_memcmp_format(x);
  uint64_t const zero_leading_part = encoded >> 1;

  auto const byteArray = uint64_to_big_endian_byte_array(zero_leading_part);
  byte_string bs{byteArray.data(), byteArray.size()};

  // we are adding a zero to the front so we need 1 byte more at the end
  std::byte const rest = static_cast<std::byte>(encoded << 7);
  bs.push_back(rest);
  return bs;
#else
  // This should never be called when the define is turned off
  FATAL_ERROR_ABORT();
#endif  // USE_FAST_DOUBLE_MEMCMP_ENCODING
}

auto zkd::double_to_byte_string_fixed_length_fast(double const x)
    -> zkd::byte_string {
#ifdef USE_FAST_DOUBLE_MEMCMP_ENCODING
  uint64_t const encoded = encode_double_to_fast_memcmp_format(x);
  auto const byteArray = uint64_to_big_endian_byte_array(encoded);
  return {byteArray.data(), byteArray.size()};
#else
  // This should never be called when the define is turned off
  FATAL_ERROR_ABORT();
#endif  // USE_FAST_DOUBLE_MEMCMP_ENCODING
}

template<>
auto zkd::from_bit_reader_fixed_length<double>(BitReader& r) -> double {
  bool isPositive = r.next_or_zero() == Bit::ONE;

  auto exp = r.read_big_endian_bits(11);
  auto base = r.read_big_endian_bits(52);
  if (!isPositive) {
    exp ^= (uint64_t{1} << 11) - 1;
    base ^= (uint64_t{1} << 52) - 1;
  }

  return construct_double({isPositive, exp, base});
}

template<typename T>
auto zkd::from_byte_string_fixed_length(byte_string_view bs) -> T {
  T result = 0;
  static_assert(std::is_integral_v<T>);
  if constexpr (std::is_unsigned_v<T>) {
    for (size_t i = 0; i < sizeof(T); i++) {
      result |= std::to_integer<uint64_t>(bs[i]) << (56 - 8 * i);
    }
  } else {
    abort();
  }

  return result;
}

template auto zkd::from_byte_string_fixed_length<uint64_t>(byte_string_view)
    -> uint64_t;

template<>
auto zkd::from_byte_string_fixed_length<double>(byte_string_view bs) -> double {
  BitReader r(bs);
  return from_bit_reader_fixed_length<double>(r);
}

std::ostream& operator<<(std::ostream& ostream,
                         zkd::byte_string const& string) {
  return ::operator<<(ostream, byte_string_view{string});
}

std::ostream& operator<<(std::ostream& ostream, byte_string_view string) {
  ostream << "[0x ";
  bool first = true;
  for (auto const& it : string) {
    if (!first) {
      ostream << " ";
    }
    first = false;
    ostream << std::hex << std::setfill('0') << std::setw(2)
            << std::to_integer<unsigned>(it);
  }
  ostream << "]";
  return ostream;
}

std::ostream& zkd::operator<<(std::ostream& ostream,
                              zkd::CompareResult const& cr) {
  ostream << "CR{";
  ostream << "flag=" << cr.flag;
  ostream << ", saveMin=" << cr.saveMin;
  ostream << ", saveMax=" << cr.saveMax;
  ostream << ", outStep=" << cr.outStep;
  ostream << "}";
  return ostream;
}
