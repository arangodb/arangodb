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
#include "Auth/UserChangeDescription.h"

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

TEST(UserChangeDescriptionTest, new_user) {
  User user = makeUser();
  EXPECT_EQ("active=true", describeNewUser(user));
}

TEST(UserChangeDescriptionTest, new_inactive_user_with_data) {
  User user = makeUser();
  user.setActive(false);
  user.setUserData(json(R"({"name":"Alice"})"));
  EXPECT_EQ("active=false, userData set", describeNewUser(user));
}

TEST(UserChangeDescriptionTest, permissions_of_new_user_are_irrelevant) {
  User user = makeUser();
  user.grantDatabase("db1", Level::RW);
  user.grantCollection("db1", "c1", Level::RO);
  EXPECT_EQ("active=true", describeNewUser(user));
}

TEST(UserChangeDescriptionTest, unchanged_user) {
  User before = makeUser();
  User after = before;
  EXPECT_EQ(std::nullopt, describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, password_change_does_not_reveal_secrets) {
  User before = makeUser();
  User after = before;
  after.updatePassword("n3w-s3cr3t");
  auto description = describeUserChange(before, after);
  ASSERT_TRUE(description.has_value());
  EXPECT_EQ("password changed", *description);
  EXPECT_EQ(std::string::npos, description->find(after.passwordHash()));
  EXPECT_EQ(std::string::npos, description->find(after.passwordSalt()));
}

TEST(UserChangeDescriptionTest, deactivation) {
  User before = makeUser();
  User after = before;
  after.setActive(false);
  EXPECT_EQ("active: true -> false", describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, activation) {
  User before = makeUser();
  before.setActive(false);
  User after = before;
  after.setActive(true);
  EXPECT_EQ("active: false -> true", describeUserChange(before, after));
}

// storeUser relies on this when replacing a user: the replacement is built
// with a fresh salt, so it always counts as a password change, even if the
// password is the same
TEST(UserChangeDescriptionTest, replacing_with_the_same_password_is_a_change) {
  User before = makeUser();
  User after = User::newUser("alice", kPassword);
  EXPECT_EQ("password changed", describeUserChange(before, after));
}

// an update keeps the salt, so setting the same password changes nothing
TEST(UserChangeDescriptionTest, updating_to_the_same_password_is_no_change) {
  User before = makeUser();
  User after = before;
  after.updatePassword(kPassword);
  EXPECT_EQ(std::nullopt, describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, user_data_removal) {
  User before = makeUser();
  before.setUserData(json(R"({"name":"Alice"})"));
  User after = before;
  after.setUserData(velocypack::Builder());
  EXPECT_EQ("userData changed", describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, missing_to_empty_user_data_is_a_change) {
  User before = makeUser();
  User after = before;
  after.setUserData(json("{}"));
  EXPECT_EQ("userData changed", describeUserChange(before, after));
  EXPECT_EQ("userData changed", describeUserChange(after, before));
}

TEST(UserChangeDescriptionTest, null_to_empty_user_data_is_a_change) {
  User before = makeUser();
  before.setUserData(json("null"));
  User after = before;
  after.setUserData(json("{}"));
  EXPECT_EQ("userData changed", describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, same_user_data_is_no_change) {
  User before = makeUser();
  before.setUserData(json(R"({"name":"Alice"})"));
  User after = before;
  after.setUserData(json(R"({"name":"Alice"})"));
  EXPECT_EQ(std::nullopt, describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, new_user_with_empty_user_data) {
  User user = makeUser();
  user.setUserData(json("{}"));
  EXPECT_EQ("active=true, userData set", describeNewUser(user));
}

TEST(UserChangeDescriptionTest, user_data_and_config_data) {
  User before = makeUser();
  User after = before;
  after.setUserData(json(R"({"name":"Alice"})"));
  after.setConfigData(json(R"({"graphs":{}})"));
  EXPECT_EQ("userData changed, configData changed",
            describeUserChange(before, after));
}

// Under RBAC, which FedRAMP deployments always use, database and collection
// permissions and access tokens are switched off.
TEST(UserChangeDescriptionTest, permission_and_token_changes_are_no_changes) {
  User before = makeUser();
  before.grantDatabase("db1", Level::RO);
  User after = before;
  after.grantDatabase("db1", Level::RW);
  after.grantCollection("db2", "c1", Level::RO);
  after.removeDatabase("db1");
  velocypack::Builder token;
  ASSERT_TRUE(after.createAccessToken("ci", kFarFuture, token).ok());
  EXPECT_EQ(std::nullopt, describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, permission_changes_are_not_described) {
  User before = makeUser();
  User after = before;
  after.grantDatabase("db1", Level::RW);
  after.setActive(false);
  EXPECT_EQ("active: true -> false", describeUserChange(before, after));
}

TEST(UserChangeDescriptionTest, multiple_changes_in_stable_order) {
  User before = makeUser();
  User after = before;
  after.setConfigData(json(R"({"graphs":{}})"));
  after.setUserData(json(R"({"name":"Alice"})"));
  after.setActive(false);
  after.updatePassword("other");
  EXPECT_EQ(
      "password changed, active: true -> false, userData changed, "
      "configData changed",
      describeUserChange(before, after));
}

}  // namespace arangodb::auth
