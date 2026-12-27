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
#include "VocBase/CollectionSampleOptions.h"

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

TEST(CollectionSampleOptionsTest, parses_minimal_request) {
  auto const result = parse(R"({"format": "keys", "count": 10})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ((CollectionSampleOptions{.format = CollectionSampleFormat::kKeys,
                                     .seed = kDefaultSeed,
                                     .count = 10}),
            result.get());
}

TEST(CollectionSampleOptionsTest, accepts_full_range_seed_string) {
  auto const result = parse(R"({"format": "keys", "count": 1,
                                "seed": "18446744073709551615"})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(18446744073709551615ULL, result->seed);
}

// A null seed counts as a missing one, so the server draws the seed and
// returns it.
TEST(CollectionSampleOptionsTest, null_seed_means_default_seed) {
  auto const result = parse(R"({"format": "keys", "count": 1, "seed": null})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(kDefaultSeed, result->seed);
}

TEST(CollectionSampleOptionsTest, accepts_count_at_limit) {
  auto const result = parse(R"({"format": "keys", "count": 100})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(100U, result->count);
}

TEST(CollectionSampleOptionsTest, rejects_count_above_limit) {
  expectBadParameter(R"({"format": "keys", "count": 101})",
                     "--collection-sample.max-count");
}

TEST(CollectionSampleOptionsTest, max_count_zero_disables_limit) {
  auto const body = velocypack::Parser::fromJson(
      R"({"format": "keys", "count": 18446744073709551615})");
  auto const result = parseCollectionSampleRequest(
      body->slice(), CollectionSampleLimits{.maxCount = 0}, kDefaultSeed);
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(18446744073709551615ULL, result->count);
}

TEST(CollectionSampleOptionsTest, rejects_body_that_is_not_an_object) {
  for (auto const* json : {"[]", R"("count")", "42", "null"}) {
    auto const result = parse(json);
    EXPECT_EQ(TRI_ERROR_BAD_PARAMETER, result.errorNumber()) << json;
  }
}

TEST(CollectionSampleOptionsTest, rejects_missing_attributes) {
  expectBadParameter(R"({"count": 1})", "'format'");
  expectBadParameter(R"({"format": "keys"})", "'count'");
}

TEST(CollectionSampleOptionsTest, rejects_unknown_attributes) {
  expectBadParameter(R"({"format": "keys", "count": 1, "limit": 1})",
                     "'limit'");
  expectBadParameter(R"({"format": "keys", "count": 1, "Count": 1})",
                     "'Count'");
  expectBadParameter(R"({"format": "keys", "count": 1, "method": "bottomK"})",
                     "'method'");
  expectBadParameter(R"({"format": "keys", "count": 1, "shuffle": true})",
                     "'shuffle'");
}

TEST(CollectionSampleOptionsTest, rejects_unsupported_formats) {
  for (auto const* format : {R"("documents")", R"({"projections": ["a"]})",
                             R"("Keys")", "1", "null"}) {
    expectBadParameter(std::string{R"({"count": 1, "format": )"} + format + "}",
                       "format");
  }
}

TEST(CollectionSampleOptionsTest, rejects_counts_that_are_not_integers) {
  for (auto const* count : {"-1", R"("10")", "null", "true", "[10]"}) {
    expectBadParameter(
        std::string{R"({"format": "keys", "count": )"} + count + "}", "count");
  }
}

TEST(CollectionSampleOptionsTest, truncates_fractional_count) {
  auto const result = parse(R"({"format": "keys", "count": 1.5})");
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(1U, result->count);
}

TEST(CollectionSampleOptionsTest, rejects_invalid_seeds) {
  for (auto const* seed :
       {R"("")", R"("-1")", R"("1.5")", R"(" 1")", R"("0x10")",
        R"("18446744073709551616")", "42", "-1", "1.5", "true", "[1]"}) {
    expectBadParameter(
        std::string{R"({"format": "keys", "count": 1, "seed": )"} + seed + "}",
        "seed");
  }
}

TEST(CollectionSampleOptionsTest, shard_body_round_trips) {
  auto const options = CollectionSampleOptions{.seed = 1ULL << 63, .count = 7};
  auto const body = buildShardSampleBody(options);
  EXPECT_EQ("9223372036854775808", body.slice().get("seed").copyString());
  auto const result =
      parseCollectionSampleRequest(body.slice(), kLimits, kDefaultSeed);
  ASSERT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(options, result.get());
}
