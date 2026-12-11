////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2024 ArangoDB GmbH, Cologne, Germany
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

// Compares the word-based zkd::QueryBox against a bit-by-bit reference
// implementation of the z-curve box operations on random inputs.

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <random>
#include <sstream>
#include <vector>

#include "Zkd/ZkdHelper.h"

#include "gtest/gtest.h"

using namespace arangodb;
using namespace arangodb::zkd;

namespace {
namespace reference {

auto testInBox(byte_string_view cur, byte_string_view min, byte_string_view max,
               std::size_t dimensions) -> bool {
  std::size_t maxSize = std::max({cur.size(), min.size(), max.size()});
  BitReader curReader(cur);
  BitReader minReader(min);
  BitReader maxReader(max);
  std::vector<std::pair<bool, bool>> decided(dimensions);
  std::size_t dim = 0;
  for (std::size_t i = 0; i < 8 * maxSize; i++) {
    auto curBit = curReader.next().value_or(Bit::ZERO);
    auto minBit = minReader.next().value_or(Bit::ZERO);
    auto maxBit = maxReader.next().value_or(Bit::ZERO);
    if (!decided[dim].first) {
      if (curBit == Bit::ZERO && minBit == Bit::ONE) {
        return false;
      } else if (curBit == Bit::ONE && minBit == Bit::ZERO) {
        decided[dim].first = true;
      }
    }
    if (!decided[dim].second) {
      if (curBit == Bit::ONE && maxBit == Bit::ZERO) {
        return false;
      } else if (curBit == Bit::ZERO && maxBit == Bit::ONE) {
        decided[dim].second = true;
      }
    }
    dim = (dim + 1) % dimensions;
  }
  return true;
}

auto compareWithBox(byte_string_view cur, byte_string_view min,
                    byte_string_view max, std::size_t dimensions)
    -> std::vector<CompareResult> {
  std::vector<CompareResult> result(dimensions);
  std::size_t maxSize = std::max({cur.size(), min.size(), max.size()});
  BitReader curReader(cur);
  BitReader minReader(min);
  BitReader maxReader(max);
  for (std::size_t i = 0; i < 8 * maxSize; i++) {
    std::size_t const step = i / dimensions;
    std::size_t const dim = i % dimensions;
    auto curBit = curReader.next().value_or(Bit::ZERO);
    auto minBit = minReader.next().value_or(Bit::ZERO);
    auto maxBit = maxReader.next().value_or(Bit::ZERO);
    auto& r = result[dim];
    if (r.flag == 0) {
      if (r.saveMin == CompareResult::max) {
        if (curBit == Bit::ZERO && minBit == Bit::ONE) {
          r.outStep = step;
          r.flag = -1;
        } else if (curBit == Bit::ONE && minBit == Bit::ZERO) {
          r.saveMin = step;
        }
      }
      if (r.saveMax == CompareResult::max) {
        if (curBit == Bit::ONE && maxBit == Bit::ZERO) {
          r.outStep = step;
          r.flag = 1;
        } else if (curBit == Bit::ZERO && maxBit == Bit::ONE) {
          r.saveMax = step;
        }
      }
    }
  }
  return result;
}

auto getNextZValue(byte_string_view cur, byte_string_view min,
                   std::vector<CompareResult>& cmpResult)
    -> std::optional<byte_string> {
  auto result = byte_string{cur};
  auto const dims = cmpResult.size();
  auto minOutstepIter = std::min_element(
      cmpResult.begin(), cmpResult.end(), [&](auto const& a, auto const& b) {
        if (a.flag == 0) {
          return false;
        }
        if (b.flag == 0) {
          return true;
        }
        return a.outStep < b.outStep;
      });
  auto const d = std::distance(cmpResult.begin(), minOutstepIter);
  RandomBitReader nisp(cur);
  std::size_t changeBP = dims * minOutstepIter->outStep + d;

  if (minOutstepIter->flag > 0) {
    bool updateDims = false;
    while (changeBP != 0 && !updateDims) {
      --changeBP;
      if (nisp.getBit(changeBP) == Bit::ZERO) {
        auto dim = changeBP % dims;
        auto step = changeBP / dims;
        if (cmpResult[dim].saveMax <= step) {
          cmpResult[dim].saveMin = step;
          cmpResult[dim].flag = 0;
          updateDims = true;
        }
      }
    }
    if (!updateDims) {
      return std::nullopt;
    }
  }

  RandomBitManipulator rbm(result);
  rbm.setBit(changeBP, Bit::ONE);
  auto minReader = RandomBitReader{min};
  for (std::size_t dim = 0; dim < dims; dim++) {
    auto& cmpRes = cmpResult[dim];
    if (cmpRes.flag >= 0) {
      auto bp = dims * cmpRes.saveMin + dim;
      for (std::size_t i = changeBP + 1; i < rbm.bits(); ++i) {
        if (i % dims != dim) {
          continue;
        }
        rbm.setBit(i, changeBP >= bp ? Bit::ZERO : minReader.getBit(i));
      }
    } else {
      for (std::size_t i = dim; i < rbm.bits(); i += dims) {
        rbm.setBit(i, minReader.getBit(i));
      }
    }
  }
  return result;
}

}  // namespace reference

auto equal(CompareResult const& a, CompareResult const& b) -> bool {
  return a.flag == b.flag && a.outStep == b.outStep &&
         a.saveMin == b.saveMin && a.saveMax == b.saveMax;
}

struct Case {
  std::size_t dims;
  byte_string cur;
  byte_string min;
  byte_string max;
};

// Checks all operations on one case and returns false on the first mismatch.
auto checkCase(Case const& c) -> bool {
  QueryBox const box{c.min, c.max, c.dims};
  auto const context = [&] {
    std::stringstream ss;
    ss << "dims=" << c.dims << " cur=" << c.cur << " min=" << c.min
       << " max=" << c.max;
    return ss.str();
  };

  auto const expectedInBox =
      reference::testInBox(c.cur, c.min, c.max, c.dims);
  EXPECT_EQ(box.contains(c.cur), expectedInBox) << context();
  EXPECT_EQ(testInBox(c.cur, c.min, c.max, c.dims), expectedInBox)
      << context();

  auto expectedCmp = reference::compareWithBox(c.cur, c.min, c.max, c.dims);
  std::vector<CompareResult> cmp(c.dims);
  box.compare(c.cur, cmp);
  for (std::size_t i = 0; i < c.dims; ++i) {
    EXPECT_TRUE(equal(cmp[i], expectedCmp[i]))
        << context() << " dim=" << i << " got=" << cmp[i]
        << " expected=" << expectedCmp[i];
  }

  if (!expectedInBox) {
    auto const expectedNext = reference::getNextZValue(c.cur, c.min, expectedCmp);
    byte_string next = "1111"_bs;  // nextZValue must overwrite this
    bool const hasNext = box.nextZValue(c.cur, cmp, next);
    EXPECT_EQ(hasNext, expectedNext.has_value()) << context();
    if (hasNext && expectedNext.has_value()) {
      EXPECT_EQ(next, *expectedNext) << context();
    }
    for (std::size_t i = 0; i < c.dims; ++i) {
      EXPECT_TRUE(equal(cmp[i], expectedCmp[i]))
          << context() << " after next, dim=" << i << " got=" << cmp[i]
          << " expected=" << expectedCmp[i];
    }
  }
  return !::testing::Test::HasFailure();
}

class Zkd_QueryBoxTest : public ::testing::Test {
 protected:
  void SetUp() override {
    _seed = std::random_device{}();
    _rng.seed(_seed);
  }

  auto randomBytes(std::size_t n) -> byte_string {
    byte_string s(n, std::byte{0});
    for (auto& b : s) {
      b = std::byte(static_cast<std::uint8_t>(_rng()));
    }
    return s;
  }

  // a value of one dimension as stored in the index, or an infinite bound
  auto randomDimensionValue() -> byte_string {
    switch (_rng() % 8) {
      case 0:
        return byte_string{std::byte{0}};  // -infinity bound
      case 1:
        return byte_string{std::byte{0x80}};  // +infinity bound
      case 2:
      case 3: {
        // few distinct values, so that equal coordinates are common
        auto x = static_cast<double>(static_cast<int>(_rng() % 9) - 4);
        return into_zero_leading_fixed_length_byte_string(x);
      }
      default: {
        std::uniform_real_distribution<double> dist(-1000.0, 1000.0);
        return into_zero_leading_fixed_length_byte_string(dist(_rng));
      }
    }
  }

  auto randomPoint(std::size_t dims) -> byte_string {
    std::vector<byte_string> v;
    for (std::size_t i = 0; i < dims; ++i) {
      v.push_back(randomDimensionValue());
    }
    return interleave(v);
  }

  unsigned _seed{};
  std::mt19937_64 _rng;
};

}  // namespace

TEST_F(Zkd_QueryBoxTest, matches_reference_on_index_values) {
  SCOPED_TRACE(std::format("seed: {}", _seed));
  for (std::size_t round = 0; round < 20000; ++round) {
    std::size_t const dims = 1 + _rng() % 10;
    auto a = randomPoint(dims);
    auto b = randomPoint(dims);
    if (_rng() % 4 != 0 && b < a) {
      std::swap(a, b);  // mostly non-empty boxes along the curve
    }
    Case c{dims, randomPoint(dims), std::move(a), std::move(b)};
    // keys from the index never use the infinity marker
    if (_rng() % 2 == 0) {
      std::vector<byte_string> v;
      for (std::size_t i = 0; i < dims; ++i) {
        std::uniform_real_distribution<double> dist(-1000.0, 1000.0);
        v.push_back(into_zero_leading_fixed_length_byte_string(dist(_rng)));
      }
      c.cur = interleave(v);
    }
    if (!checkCase(c)) {
      return;
    }
  }
}

TEST_F(Zkd_QueryBoxTest, matches_reference_on_arbitrary_bytes) {
  SCOPED_TRACE(std::format("seed: {}", _seed));
  for (std::size_t round = 0; round < 20000; ++round) {
    Case c{1 + _rng() % 70, randomBytes(_rng() % 24), randomBytes(_rng() % 24),
           randomBytes(_rng() % 24)};
    if (!checkCase(c)) {
      return;
    }
  }
}

TEST_F(Zkd_QueryBoxTest, matches_reference_near_the_box) {
  SCOPED_TRACE(std::format("seed: {}", _seed));
  // cur differs from min or max in a single bit, which exercises ties
  for (std::size_t round = 0; round < 20000; ++round) {
    std::size_t const dims = 1 + _rng() % 6;
    auto min = randomPoint(dims);
    auto max = randomPoint(dims);
    auto cur = (_rng() % 2 == 0) ? min : max;
    auto const bit = _rng() % (8 * cur.size());
    cur[bit / 8] ^= std::byte{0x80} >> (bit % 8);
    if (!checkCase(Case{dims, std::move(cur), std::move(min), std::move(max)})) {
      return;
    }
  }
}
