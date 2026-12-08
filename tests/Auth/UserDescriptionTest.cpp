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

#include "gtest/gtest.h"

#include "Auth/Common.h"
#include "Auth/User.h"

#include <velocypack/Builder.h>
#include <velocypack/Parser.h>

namespace arangodb::auth {
namespace {

constexpr char kPassword[] = "s3cr3t-p4ssw0rd";
constexpr double kFarFuture = 4102444800.0;  // 2100-01-01

User makeUser() { return User::newUser("alice", kPassword); }

velocypack::Builder json(std::string_view text) {
  return std::move(*velocypack::Parser::fromJson(text));
}

}  // namespace

TEST(UserDescriptionTest, new_user) {
  User user = makeUser();
  EXPECT_EQ("active=true", user.describe());
}

TEST(UserDescriptionTest, new_inactive_user_with_data) {
  User user = makeUser();
  user.setActive(false);
  user.setUserData(json(R"({"name":"Alice"})"));
  EXPECT_EQ("active=false, userData set", user.describe());
}

TEST(UserDescriptionTest, permissions_of_new_user_are_irrelevant) {
  User user = makeUser();
  user.grantDatabase("db1", Level::RW);
  user.grantCollection("db1", "c1", Level::RO);
  EXPECT_EQ("active=true", user.describe());
}

TEST(UserDescriptionTest, unchanged_user) {
  User before = makeUser();
  User after = before;
  EXPECT_EQ(std::nullopt, before.describeChangeTo(after));
}

TEST(UserDescriptionTest, password_change_does_not_reveal_secrets) {
  User before = makeUser();
  User after = before;
  after.updatePassword("n3w-s3cr3t");
  auto description = before.describeChangeTo(after);
  ASSERT_TRUE(description.has_value());
  EXPECT_EQ("password changed", *description);
  EXPECT_EQ(std::string::npos, description->find(after.passwordHash()));
  EXPECT_EQ(std::string::npos, description->find(after.passwordSalt()));
}

TEST(UserDescriptionTest, deactivation) {
  User before = makeUser();
  User after = before;
  after.setActive(false);
  EXPECT_EQ("active: true -> false", before.describeChangeTo(after));
}

TEST(UserDescriptionTest, activation) {
  User before = makeUser();
  before.setActive(false);
  User after = before;
  after.setActive(true);
  EXPECT_EQ("active: false -> true", before.describeChangeTo(after));
}

// storeUser relies on this when replacing a user: the replacement is built
// with a fresh salt, so it always counts as a password change, even if the
// password is the same
TEST(UserDescriptionTest, replacing_with_the_same_password_is_a_change) {
  User before = makeUser();
  User after = User::newUser("alice", kPassword);
  EXPECT_EQ("password changed", before.describeChangeTo(after));
}

// an update keeps the salt, so setting the same password changes nothing
TEST(UserDescriptionTest, updating_to_the_same_password_is_no_change) {
  User before = makeUser();
  User after = before;
  after.updatePassword(kPassword);
  EXPECT_EQ(std::nullopt, before.describeChangeTo(after));
}

TEST(UserDescriptionTest, user_data_removal) {
  User before = makeUser();
  before.setUserData(json(R"({"name":"Alice"})"));
  User after = before;
  after.setUserData(velocypack::Builder());
  EXPECT_EQ("userData changed", before.describeChangeTo(after));
}

TEST(UserDescriptionTest, missing_to_empty_user_data_is_a_change) {
  User before = makeUser();
  User after = before;
  after.setUserData(json("{}"));
  EXPECT_EQ("userData changed", before.describeChangeTo(after));
  EXPECT_EQ("userData changed", after.describeChangeTo(before));
}

TEST(UserDescriptionTest, null_to_empty_user_data_is_a_change) {
  User before = makeUser();
  before.setUserData(json("null"));
  User after = before;
  after.setUserData(json("{}"));
  EXPECT_EQ("userData changed", before.describeChangeTo(after));
}

TEST(UserDescriptionTest, same_user_data_is_no_change) {
  User before = makeUser();
  before.setUserData(json(R"({"name":"Alice"})"));
  User after = before;
  after.setUserData(json(R"({"name":"Alice"})"));
  EXPECT_EQ(std::nullopt, before.describeChangeTo(after));
}

TEST(UserDescriptionTest, new_user_with_empty_user_data) {
  User user = makeUser();
  user.setUserData(json("{}"));
  EXPECT_EQ("active=true, userData set", user.describe());
}

TEST(UserDescriptionTest, user_data_and_config_data) {
  User before = makeUser();
  User after = before;
  after.setUserData(json(R"({"name":"Alice"})"));
  after.setConfigData(json(R"({"graphs":{}})"));
  EXPECT_EQ("userData changed, configData changed",
            before.describeChangeTo(after));
}

// Under RBAC, which FedRAMP deployments always use, database and collection
// permissions and access tokens are switched off.
TEST(UserDescriptionTest, permission_and_token_changes_are_no_changes) {
  User before = makeUser();
  before.grantDatabase("db1", Level::RO);
  User after = before;
  after.grantDatabase("db1", Level::RW);
  after.grantCollection("db2", "c1", Level::RO);
  after.removeDatabase("db1");
  velocypack::Builder token;
  ASSERT_TRUE(after.createAccessToken("ci", kFarFuture, token).ok());
  EXPECT_EQ(std::nullopt, before.describeChangeTo(after));
}

TEST(UserDescriptionTest, permission_changes_are_not_described) {
  User before = makeUser();
  User after = before;
  after.grantDatabase("db1", Level::RW);
  after.setActive(false);
  EXPECT_EQ("active: true -> false", before.describeChangeTo(after));
}

TEST(UserDescriptionTest, missing_to_empty_config_data_is_a_change) {
  User before = makeUser();
  User after = before;
  after.setConfigData(json("{}"));
  EXPECT_EQ("configData changed", before.describeChangeTo(after));
  EXPECT_EQ("configData changed", after.describeChangeTo(before));
}

TEST(UserDescriptionTest, multiple_changes_in_stable_order) {
  User before = makeUser();
  User after = before;
  after.setConfigData(json(R"({"graphs":{}})"));
  after.setUserData(json(R"({"name":"Alice"})"));
  after.setActive(false);
  after.updatePassword("other");
  EXPECT_EQ(
      "password changed, active: true -> false, userData changed, "
      "configData changed",
      before.describeChangeTo(after));
}

}  // namespace arangodb::auth
