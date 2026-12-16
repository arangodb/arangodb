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

#include "Auth/TokenCache.h"
#include "Basics/system-functions.h"
#include "Ssl/jwt.h"

#include <velocypack/Builder.h>

#include <chrono>
#include <string_view>
#include <thread>

using namespace arangodb;

namespace {
constexpr std::string_view kSecret = "ThisIsAThirtyTwoByteJwtSecret123";
constexpr std::string_view kOtherSecret = "ThisIsAnotherThirtyTwoByteSecret";

std::string makeJwt(std::string_view secret, double exp,
                    std::string_view iss = "arangodb") {
  velocypack::Builder body;
  {
    velocypack::ObjectBuilder guard(&body);
    body.add("server_id", velocypack::Value("PRMR-1"));
    body.add("iss", velocypack::Value(iss));
    body.add("exp", velocypack::Value(exp));
  }
  return rest::SslInterface::jwt::generateRawJwt(secret, body.slice());
}

class TokenCacheTest : public ::testing::Test {
 protected:
  TokenCacheTest() : cache(nullptr, 60.0) {
    cache.setJwtSecrets(
        auth::AuthInfo{.activeSecret = auth::HS256Key{std::string{kSecret}}});
  }

  auth::TokenCache::Entry check(std::string const& jwt) {
    return cache.checkAuthentication(rest::AuthenticationMethod::JWT,
                                     ServerState::Mode::DEFAULT, jwt);
  }

  auth::TokenCache cache;
};
}  // namespace

TEST_F(TokenCacheTest, accepts_valid_jwt) {
  auto entry = check(makeJwt(kSecret, TRI_microtime() + 3600));
  EXPECT_TRUE(entry.authenticated());
  EXPECT_FALSE(entry.credentialsExpired());
}

TEST_F(TokenCacheTest, reports_expired_jwt) {
  auto entry = check(makeJwt(kSecret, TRI_microtime() - 10));
  EXPECT_FALSE(entry.authenticated());
  EXPECT_TRUE(entry.credentialsExpired());
}

TEST_F(TokenCacheTest, reports_cached_jwt_that_expired_since) {
  auto const jwt = makeJwt(kSecret, TRI_microtime() + 0.5);
  ASSERT_TRUE(check(jwt).authenticated());

  std::this_thread::sleep_for(std::chrono::milliseconds(600));

  auto entry = check(jwt);
  EXPECT_FALSE(entry.authenticated());
  EXPECT_TRUE(entry.credentialsExpired());
}

TEST_F(TokenCacheTest, expired_jwt_with_bad_signature_is_invalid) {
  auto entry = check(makeJwt(kOtherSecret, TRI_microtime() - 10));
  EXPECT_FALSE(entry.authenticated());
  EXPECT_FALSE(entry.credentialsExpired());
}

TEST_F(TokenCacheTest, expired_jwt_with_invalid_claims_is_invalid) {
  auto entry = check(makeJwt(kSecret, TRI_microtime() - 10, "someone-else"));
  EXPECT_FALSE(entry.authenticated());
  EXPECT_FALSE(entry.credentialsExpired());
}

TEST_F(TokenCacheTest, malformed_jwt_is_invalid) {
  auto entry = check("not.a-jwt");
  EXPECT_FALSE(entry.authenticated());
  EXPECT_FALSE(entry.credentialsExpired());
}
