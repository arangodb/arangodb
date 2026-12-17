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
////////////////////////////////////////////////////////////////////////////////

#include <gmock/gmock.h>
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include "Basics/VelocyPackAssertions.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"

#include <velocypack/Builder.h>
#include <velocypack/Slice.h>

#include <tuple>

namespace arangodb::tests {

using ::testing::HasSubstr;
using velocypack::operator""_vpack;

TEST(VelocyPackAssertionsTest, EqualValuesMatchWhateverTheKeyOrder) {
  EXPECT_TRUE(EqualsVPack(R"({"a":1,"b":{"c":[1,"x"]}})"_vpack,
                          R"({"b":{"c":[1,"x"]},"a":1})"_vpack));
}

TEST(VelocyPackAssertionsTest, EveryDivergenceIsReportedAtItsPath) {
  auto const result =
      EqualsVPack(R"({"a":1,"b":{"c":2},"d":[1,2]})"_vpack,
                  R"({"b":{"c":3},"d":[1,2,3],"e":true})"_vpack);
  ASSERT_FALSE(result);
  EXPECT_THAT(result.message(), HasSubstr("a: missing"));
  EXPECT_THAT(result.message(), HasSubstr("b.c: expected 2, actual 3"));
  EXPECT_THAT(result.message(), HasSubstr("d: expected [1,2], actual [1,2,3]"));
  EXPECT_THAT(result.message(), HasSubstr("e: unexpected true"));
}

TEST(VelocyPackAssertionsTest, IntegerAndDoubleDiffer) {
  velocypack::Builder asDouble;
  asDouble.openObject();
  asDouble.add("a", velocypack::Value(2.0));
  asDouble.close();
  EXPECT_FALSE(EqualsVPack(R"({"a":2})"_vpack, asDouble.slice()));
}

TEST(VelocyPackAssertionsTest, IntegerEncodingsMatch) {
  velocypack::Builder asUInt;
  asUInt.add(velocypack::Value(uint64_t{300}));
  velocypack::Builder asInt;
  asInt.add(velocypack::Value(int64_t{300}));
  EXPECT_TRUE(EqualsVPack(asUInt.slice(), asInt.slice()));
}

TEST(VelocyPackAssertionsTest, MissingValueIsNotNull) {
  EXPECT_FALSE(EqualsVPack(velocypack::Slice::nullSlice(),
                           velocypack::Slice::noneSlice()));
  EXPECT_FALSE(EqualsVPack(R"({"a":null})"_vpack, R"({})"_vpack));
  EXPECT_FALSE(EqualsVPack(R"([1])"_vpack, R"([1,null])"_vpack));
  EXPECT_FALSE(EqualsVPack(R"([1,null])"_vpack, R"([1])"_vpack));
  EXPECT_TRUE(EqualsVPack(velocypack::Slice::noneSlice(),
                          velocypack::Slice::noneSlice()));
}

TEST(VelocyPackAssertionsTest, StringsCompareByBytes) {
  // same letter, composed vs decomposed
  EXPECT_FALSE(EqualsVPack(R"("\u00e9")"_vpack, R"("e\u0301")"_vpack));
}

TEST(VelocyPackAssertionsTest, DuplicateKeyIsReported) {
  velocypack::Builder duplicated;
  duplicated.openObject();
  duplicated.add("a", velocypack::Value(1));
  duplicated.add("a", velocypack::Value(1));
  duplicated.close();

  auto const inActual = EqualsVPack(R"({"a":1})"_vpack, duplicated.slice());
  ASSERT_FALSE(inActual);
  EXPECT_THAT(inActual.message(), HasSubstr("a: duplicate in actual"));

  auto const inExpected = EqualsVPack(duplicated.slice(), R"({"a":1})"_vpack);
  ASSERT_FALSE(inExpected);
  EXPECT_THAT(inExpected.message(), HasSubstr("a: duplicate in expected"));
}

TEST(VelocyPackAssertionsTest, ArrayElementIsReportedAtItsIndex) {
  auto const result =
      EqualsVPack(R"({"d":[1,2]})"_vpack, R"({"d":[1,3]})"_vpack);
  ASSERT_FALSE(result);
  EXPECT_THAT(result.message(), HasSubstr("d[1]: expected 2, actual 3"));
}

TEST(VelocyPackAssertionsTest, ObjectAndArrayDifferAtRoot) {
  auto const result = EqualsVPack(R"({})"_vpack, R"([])"_vpack);
  ASSERT_FALSE(result);
  EXPECT_THAT(result.message(), HasSubstr("<root>: expected {}, actual []"));
}

TEST(VelocyPackAssertionsTest, WithoutKeysStripsTheGivenKeys) {
  EXPECT_TRUE(
      EqualsVPack(R"({"b":2})"_vpack,
                  withoutKeys(R"({"a":1,"b":2})"_vpack, {"a"}).slice()));
}

TEST(VelocyPackAssertionsTest, WithoutKeysFailsOnAMissingKey) {
  EXPECT_NONFATAL_FAILURE(std::ignore = withoutKeys(R"({"a":1})"_vpack, {"b"}),
                          "no key b");
}

}  // namespace arangodb::tests
