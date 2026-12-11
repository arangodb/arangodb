////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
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

#include "gtest/gtest.h"

#include "RestHandler/RestAuthHandler.h"

#include <velocypack/Parser.h>

using namespace arangodb;

namespace {
constexpr JwtExpiryLimits kLimits{
    .defaultSeconds = 3600.0, .minSeconds = 10.0, .maxSeconds = 7200.0};

ResultT<LoginRequest> parse(std::string_view json) {
  auto body = velocypack::Parser::fromJson(json);
  return parseLoginRequest(body->slice(), kLimits);
}

void expectBadParameter(ResultT<LoginRequest> const& result,
                        std::string_view message) {
  ASSERT_TRUE(result.fail());
  EXPECT_EQ(result.errorNumber(), TRI_ERROR_HTTP_BAD_PARAMETER);
  EXPECT_EQ(result.errorMessage(), message);
}
}  // namespace

TEST(RestAuthHandlerParseLoginRequest, accepts_username_and_password) {
  auto result = parse(R"({"username": "alice", "password": "secret"})");
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->username, "alice");
  EXPECT_EQ(result->password, "secret");
  EXPECT_EQ(result->expirySeconds, kLimits.defaultSeconds);
}

// with an access token as password, the user name is optional
TEST(RestAuthHandlerParseLoginRequest, treats_missing_username_as_empty) {
  auto result = parse(R"({"password": "v1.token"})");
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->username, "");
  EXPECT_EQ(result->password, "v1.token");
}

TEST(RestAuthHandlerParseLoginRequest, treats_non_string_username_as_empty) {
  auto result = parse(R"({"username": 42, "password": "v1.token"})");
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->username, "");
}

TEST(RestAuthHandlerParseLoginRequest, rejects_non_object_body) {
  expectBadParameter(parse(R"(["alice", "secret"])"), "invalid JSON");
}

TEST(RestAuthHandlerParseLoginRequest, rejects_missing_password) {
  expectBadParameter(parse(R"({"username": "alice"})"), "invalid JSON");
}

TEST(RestAuthHandlerParseLoginRequest, rejects_non_string_password) {
  expectBadParameter(parse(R"({"username": "alice", "password": 1})"),
                     "invalid JSON");
}

TEST(RestAuthHandlerParseLoginRequest, accepts_expiry_time_within_limits) {
  auto result = parse(R"({"password": "p", "expiryTime": 10})");
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->expirySeconds, 10.0);

  result = parse(R"({"password": "p", "expiryTime": 7200})");
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->expirySeconds, 7200.0);
}

TEST(RestAuthHandlerParseLoginRequest, rejects_expiry_time_below_minimum) {
  expectBadParameter(
      parse(R"({"password": "p", "expiryTime": 9.5})"),
      "expiryTime is below the minimal allowed value of 10 seconds");
}

TEST(RestAuthHandlerParseLoginRequest, rejects_expiry_time_above_maximum) {
  expectBadParameter(
      parse(R"({"password": "p", "expiryTime": 7201})"),
      "expiryTime exceeds the maximal allowed value of 7200 seconds");
}

TEST(RestAuthHandlerParseLoginRequest, rejects_non_numeric_expiry_time) {
  expectBadParameter(parse(R"({"password": "p", "expiryTime": "10"})"),
                     "expiryTime must be a number");
}
