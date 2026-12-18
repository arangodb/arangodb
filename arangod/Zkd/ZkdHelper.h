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

#include <cstdint>
#include <cstddef>
#include <iosfwd>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace arangodb::zkd {

inline static std::byte operator""_b(unsigned long long b) {
  return std::byte{(unsigned char)b};
}

using byte_string = std::basic_string<std::byte>;
using byte_string_view = std::basic_string_view<std::byte>;

byte_string operator""_bs(const char* str, std::size_t len);
byte_string operator""_bss(const char* str, std::size_t len);

auto interleave(std::vector<byte_string> const& vec) -> byte_string;
auto transpose(byte_string_view bs, std::size_t dimensions)
    -> std::vector<byte_string>;

// How a z-value relates to a query box in one dimension. The bits of a
// dimension are compared most significant first; a "step" is the index of a
// bit within its dimension, so step s of dimension d sits at bit position
// `s * dimensions + d` of the z-value. All steps are `max` if not set.
struct alignas(32) CompareResult {
  static constexpr auto max = std::numeric_limits<std::size_t>::max();

  // -1: the value is below min in this dimension, 1: above max, 0: neither
  signed flag = 0;
  // the step at which the value leaves the box (only set if flag != 0)
  std::size_t outStep = CompareResult::max;
  // the step from which on the value is strictly greater than min
  std::size_t saveMin = CompareResult::max;
  // the step from which on the value is strictly less than max
  std::size_t saveMax = CompareResult::max;
};

std::ostream& operator<<(std::ostream& ostream, CompareResult const& string);

auto compareWithBox(byte_string_view cur, byte_string_view min,
                    byte_string_view max, std::size_t dimensions)
    -> std::vector<CompareResult>;
auto testInBox(byte_string_view cur, byte_string_view min, byte_string_view max,
               std::size_t dimensions) -> bool;

auto getNextZValue(byte_string_view cur, byte_string_view min,
                   byte_string_view max, std::vector<CompareResult>& cmpResult)
    -> std::optional<byte_string>;

// A query box given by the interleaved z-values of its lower corner `min`
// and upper corner `max`, for testing and advancing z-values against it.
//
// Bit layout. A z-value interleaves the bits of its dimensions: bit position
// `p` (0 is the most significant bit of the first byte) belongs to dimension
// `p % dimensions`, at step `p / dimensions` within that dimension.
// Comparing two values in one dimension means comparing that dimension's
// bits lexicographically, so the first position of the dimension at which
// they differ decides the result.
//
// Word representation. Instead of visiting single bits, QueryBox loads the
// z-value in 64-bit words: word `w` holds bytes `8w .. 8w+7` in big-endian
// order, so bit position `p` is bit `63 - p % 64` of word `p / 64` and
// "earlier position" means "more significant bit". A bit mask per dimension
// selects that dimension's bits in a word (see dimMasks), which turns the
// per-bit loops into a few AND/XOR operations and a count of leading or
// trailing zeros per word. Values shorter than another operand are treated
// as if padded with zero bits.
//
// The results are identical to compareWithBox, testInBox and getNextZValue,
// bit for bit; tests/Zkd/QueryBox.cpp checks this against a bit-by-bit
// reference.
class QueryBox {
 public:
  // Copies min and max into words once, so each call afterwards only loads
  // the words of the value it is given.
  QueryBox(byte_string_view min, byte_string_view max, std::size_t dimensions);

  [[nodiscard]] auto dimensions() const noexcept -> std::size_t {
    return _dimensions;
  }

  // true iff min <= cur <= max holds in every dimension
  [[nodiscard]] auto contains(byte_string_view cur) const -> bool;

  // Same result as compareWithBox(cur, min, max, dimensions), written into
  // `result`, which must have one entry per dimension: for every dimension,
  // whether and at which step cur leaves the box, and from which step on it is
  // strictly inside one of the bounds.
  void compare(byte_string_view cur, std::vector<CompareResult>& result) const;

  // Same as getNextZValue(cur, min, max, cmpResult): computes the smallest
  // z-value greater than cur that lies inside the box (BIGMIN), from the
  // result of compare(cur, cmpResult). Writes it into `result`, reusing its
  // memory, and returns false if there is none. Updates cmpResult as
  // getNextZValue does. `result` must not alias `cur`.
  auto nextZValue(byte_string_view cur, std::vector<CompareResult>& cmpResult,
                  byte_string& result) const -> bool;

 private:
  // The dimension masks of word `word`: entry `dim` holds the bits of the
  // word that belong to dimension `dim`.
  [[nodiscard]] auto dimMasks(std::size_t word) const noexcept
      -> std::span<std::uint64_t const>;
  // The latest position before `changeBP` at which cur has a 0 bit that can
  // be set without taking its dimension above max; see nextZValue.
  [[nodiscard]] auto findRaisablePosition(
      byte_string_view cur, std::vector<CompareResult> const& cmpResult,
      std::size_t changeBP) const -> std::optional<std::size_t>;
  // Word `word` of min or max; zero beyond their end.
  [[nodiscard]] auto minWord(std::size_t word) const noexcept -> std::uint64_t;
  [[nodiscard]] auto maxWord(std::size_t word) const noexcept -> std::uint64_t;

  std::size_t _dimensions;
  // min and max as words; both have the word count of the longer one
  std::vector<std::uint64_t> _min;
  std::vector<std::uint64_t> _max;
  // As 64 is not a multiple of every dimension count, the dimension that
  // owns in-word position 0 changes from word to word. It repeats every
  // _maskPeriod words, so _dimMasks holds _maskPeriod rows of _dimensions
  // masks, row r for the words w with w % _maskPeriod == r.
  std::size_t _maskPeriod;
  std::vector<std::uint64_t> _dimMasks;
};

template<typename T>
auto to_byte_string_fixed_length(T) -> zkd::byte_string;
template<typename T>
auto from_byte_string_fixed_length(byte_string_view) -> T;
template<>
auto to_byte_string_fixed_length<double>(double x) -> zkd::byte_string;

auto double_to_byte_string_fixed_length_fast(double x) -> zkd::byte_string;
auto double_to_byte_string_fixed_length_slow(double x) -> zkd::byte_string;

enum class Bit { ZERO = 0, ONE = 1 };

class BitReader {
 public:
  using iterator = typename byte_string_view::const_iterator;

  explicit BitReader(iterator begin, iterator end);
  explicit BitReader(byte_string const& str)
      : BitReader(byte_string_view{str}) {}
  explicit BitReader(byte_string_view v) : BitReader(v.cbegin(), v.cend()) {}

  auto next() -> std::optional<Bit>;
  auto next_or_zero() -> Bit { return next().value_or(Bit::ZERO); }

  auto read_big_endian_bits(unsigned bits) -> uint64_t;

 private:
  iterator _current;
  iterator _end;
  std::byte _value{};
  std::size_t _nibble = 8;
};

class ByteReader {
 public:
  using iterator = typename byte_string::const_iterator;

  explicit ByteReader(iterator begin, iterator end);

  auto next() -> std::optional<std::byte>;

 private:
  iterator _current;
  iterator _end;
};

class BitWriter {
 public:
  void append(Bit bit);
  void write_big_endian_bits(uint64_t, unsigned bits);

  auto str() && -> byte_string;

  void reserve(std::size_t amount);

 private:
  std::size_t _nibble = 0;
  std::byte _value = std::byte{0};
  byte_string _buffer;
};

struct RandomBitReader {
  explicit RandomBitReader(byte_string_view ref);

  [[nodiscard]] auto getBit(std::size_t index) const -> Bit;

  [[nodiscard]] auto bits() const -> std::size_t;

 private:
  byte_string_view _ref;
};

struct RandomBitManipulator {
  explicit RandomBitManipulator(byte_string& ref);

  [[nodiscard]] auto getBit(std::size_t index) const -> Bit;

  auto setBit(std::size_t index, Bit value) -> void;

  [[nodiscard]] auto bits() const -> std::size_t;

 private:
  byte_string& _ref;
};

template<typename T>
void into_bit_writer_fixed_length(BitWriter&, T);
template<typename T>
auto from_bit_reader_fixed_length(BitReader&) -> T;

auto into_zero_leading_fixed_length_byte_string(double x) -> byte_string;
auto into_zero_leading_fixed_length_byte_string_fast(double x) -> byte_string;
auto into_zero_leading_fixed_length_byte_string_slow(double x) -> byte_string;

struct floating_point {
  bool positive : 1;
  uint64_t exp : 11;
  uint64_t base : 52;
};

auto destruct_double(double x) -> floating_point;

auto construct_double(floating_point const& fp) -> double;

std::ostream& operator<<(std::ostream& os, struct floating_point const& fp);

}  // namespace arangodb::zkd

std::ostream& operator<<(std::ostream& ostream,
                         arangodb::zkd::byte_string const& string);
std::ostream& operator<<(std::ostream& ostream,
                         arangodb::zkd::byte_string_view string);
