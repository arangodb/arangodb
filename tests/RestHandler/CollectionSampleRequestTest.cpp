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
#include "RestHandler/CollectionSampleRequest.h"

#include "Basics/voc-errors.h"

#include <gtest/gtest.h>
#include <velocypack/Parser.h>

#include <string>

using namespace arangodb;

namespace {

constexpr auto kLimits = CollectionSampleLimits{.maxCount = 100};
constexpr auto kDefaultSeed = std::uint64_t{4711};

auto parse(std::string const& json) -> ResultT<CollectionSampleOptions> {
  auto const body = velocypack::Parser::fromJson(json);
  return parseCollectionSampleRequest(body->slice(), kLimits, kDefaultSeed);
}

void expectBadParameter(std::string const& json,
                        std::string const& messagePart) {
  auto const result = parse(json);
  ASSERT_TRUE(result.fail()) << json;
  EXPECT_EQ(TRI_ERROR_BAD_PARAMETER, result.errorNumber()) << json;
  EXPECT_NE(std::string::npos, result.errorMessage().find(messagePart))
      << json << ": " << result.errorMessage();
}

}  // namespace

TEST(CollectionSampleRequestTest, parses_minimal_request) {
  auto const result = parse(R"({"format": "keys", "count": 10})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ((CollectionSampleOptions{.format = CollectionSampleFormat::kKeys,
                                     .seed = kDefaultSeed,
                                     .count = 10}),
            result.get());
}

TEST(CollectionSampleRequestTest, accepts_full_range_seed_string) {
  auto const result = parse(R"({"format": "keys", "count": 1,
                                "seed": "18446744073709551615"})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(18446744073709551615ULL, result->seed);
}

// A null seed counts as a missing one, so the server draws the seed and
// returns it.
TEST(CollectionSampleRequestTest, null_seed_means_default_seed) {
  auto const result = parse(R"({"format": "keys", "count": 1, "seed": null})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(kDefaultSeed, result->seed);
}

TEST(CollectionSampleRequestTest, accepts_count_at_limit) {
  auto const result = parse(R"({"format": "keys", "count": 100})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(100U, result->count);
}

TEST(CollectionSampleRequestTest, rejects_count_above_limit) {
  expectBadParameter(R"({"format": "keys", "count": 101})",
                     "--collection-sample.max-count");
}

TEST(CollectionSampleRequestTest, rejects_body_that_is_not_an_object) {
  for (auto const* json : {"[]", R"("count")", "42", "null"}) {
    auto const result = parse(json);
    EXPECT_EQ(TRI_ERROR_BAD_PARAMETER, result.errorNumber()) << json;
  }
}

TEST(CollectionSampleRequestTest, rejects_missing_attributes) {
  expectBadParameter(R"({"count": 1})", "'format'");
  expectBadParameter(R"({"format": "keys"})", "'count'");
}

TEST(CollectionSampleRequestTest, rejects_unknown_attributes) {
  expectBadParameter(R"({"format": "keys", "count": 1, "limit": 1})",
                     "'limit'");
  expectBadParameter(R"({"format": "keys", "count": 1, "Count": 1})",
                     "'Count'");
}

TEST(CollectionSampleRequestTest, rejects_unsupported_formats) {
  for (auto const* format : {R"("documents")", R"({"projections": ["a"]})",
                             R"("Keys")", "1", "null"}) {
    expectBadParameter(std::string{R"({"count": 1, "format": )"} + format + "}",
                       "format");
  }
}

TEST(CollectionSampleRequestTest, rejects_counts_that_are_not_integers) {
  for (auto const* count : {"-1", R"("10")", "null", "true", "[10]"}) {
    expectBadParameter(
        std::string{R"({"format": "keys", "count": )"} + count + "}", "count");
  }
}

TEST(CollectionSampleRequestTest, truncates_fractional_count) {
  auto const result = parse(R"({"format": "keys", "count": 1.5})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(1U, result->count);
}

TEST(CollectionSampleRequestTest, uses_bottom_k_by_default) {
  auto const result = parse(R"({"format": "keys", "count": 1})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(CollectionSampleMethod::kBottomK, result->method);
  EXPECT_FALSE(result->shuffle.has_value());
}

TEST(CollectionSampleRequestTest, accepts_methods) {
  auto const bottomK =
      parse(R"({"format": "keys", "count": 1, "method": "bottomK"})");
  ASSERT_TRUE(bottomK.ok()) << bottomK.errorMessage();
  EXPECT_EQ(CollectionSampleMethod::kBottomK, bottomK->method);

  auto const reservoir =
      parse(R"({"format": "keys", "count": 1, "method": "reservoir"})");
  ASSERT_TRUE(reservoir.ok()) << reservoir.errorMessage();
  EXPECT_EQ(CollectionSampleMethod::kReservoir, reservoir->method);
}

TEST(CollectionSampleRequestTest, rejects_unknown_methods) {
  for (auto const* method :
       {R"("BottomK")", R"("bottomk")", R"("random")", "1", "null"}) {
    expectBadParameter(
        std::string{R"({"format": "keys", "count": 1, "method": )"} + method +
            "}",
        "method");
  }
}

TEST(CollectionSampleRequestTest, accepts_shuffle_flag_for_reservoir) {
  for (auto const shuffle : {true, false}) {
    auto const result = parse(
        std::string{
            R"({"format": "keys", "count": 1, "method": "reservoir", "shuffle": )"} +
        (shuffle ? "true" : "false") + "}");
    ASSERT_TRUE(result.ok()) << result.errorMessage();
    EXPECT_EQ(shuffle, result->shuffle);
  }
}

TEST(CollectionSampleRequestTest, rejects_shuffle_flag_for_bottom_k) {
  for (
      auto const* body :
      {R"({"format": "keys", "count": 1, "shuffle": true})",
       R"({"format": "keys", "count": 1, "shuffle": false})",
       R"({"format": "keys", "count": 1, "method": "bottomK", "shuffle": true})"}) {
    expectBadParameter(body, "'shuffle': only applies to method 'reservoir'");
  }
}

TEST(CollectionSampleRequestTest, rejects_shuffle_that_is_not_a_boolean) {
  for (auto const* shuffle : {R"("false")", "0", "1", "[true]"}) {
    expectBadParameter(
        std::string{
            R"({"format": "keys", "count": 1, "method": "reservoir", "shuffle": )"} +
            shuffle + "}",
        "shuffle");
  }
}

TEST(CollectionSampleRequestTest, rejects_invalid_seeds) {
  for (auto const* seed :
       {R"("")", R"("-1")", R"("1.5")", R"(" 1")", R"("0x10")",
        R"("18446744073709551616")", "42", "-1", "1.5", "true", "[1]"}) {
    expectBadParameter(
        std::string{R"({"format": "keys", "count": 1, "seed": )"} + seed + "}",
        "seed");
  }
}

TEST(CollectionSampleRequestTest, reservoir_shard_body_round_trips) {
  auto const options =
      CollectionSampleOptions{.method = CollectionSampleMethod::kReservoir,
                              .seed = 1,
                              .count = 100,
                              .shuffle = true};
  auto const body = buildShardSampleBody(options, 7, 1ULL << 63);
  EXPECT_EQ("9223372036854775808", body.slice().get("seed").copyString());
  EXPECT_EQ("reservoir", body.slice().get("method").copyString());
  EXPECT_FALSE(body.slice().get("shuffle").getBool());
  auto const result =
      parseCollectionSampleRequest(body.slice(), kLimits, kDefaultSeed);
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(
      (CollectionSampleOptions{.format = CollectionSampleFormat::kKeys,
                               .method = CollectionSampleMethod::kReservoir,
                               .seed = 1ULL << 63,
                               .count = 7,
                               .shuffle = false}),
      result.get());
}

TEST(CollectionSampleRequestTest, bottom_k_shard_body_round_trips) {
  auto const options = CollectionSampleOptions{.seed = 3, .count = 100};
  auto const body = buildShardSampleBody(options, 7, 3);
  EXPECT_EQ("bottomK", body.slice().get("method").copyString());
  auto const result =
      parseCollectionSampleRequest(body.slice(), kLimits, kDefaultSeed);
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ((CollectionSampleOptions{.format = CollectionSampleFormat::kKeys,
                                     .method = CollectionSampleMethod::kBottomK,
                                     .seed = 3,
                                     .count = 7}),
            result.get());
}
