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

#include "gmock/gmock-matchers.h"
#include "gtest/gtest.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Aql/QueryRegistry.h"
#include "Auth/User.h"
#include "Auth/UserManagerImpl.h"
#include "Cluster/ServerState.h"
#include "Logger/LogLevel.h"
#include "Logger/Logger.h"
#include "Mocks/Auth/UserManagerTester.h"
#include "Mocks/TestLogger.h"
#include "RestServer/DatabaseFeature.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Parser.h>

using namespace arangodb;
using namespace arangodb::aql;

namespace arangodb::tests::auth_info_test {

class TestQueryRegistry : public QueryRegistry {
 public:
  TestQueryRegistry() : QueryRegistry(1.0) {};
  ~TestQueryRegistry() override = default;
};

// ---------------------------------------------------------------------------
// Fixture using UserManagerTester (pure in-memory, no ApplicationServer)
// Used for tests that set the user cache directly via setAuthInfo().
// ---------------------------------------------------------------------------
class UserManagerTest : public ::testing::Test {
 protected:
  ServerState* state;
  auth::UserManagerTester um;

  UserManagerTest() : state(ServerState::instance()) {
    state->setRole(ServerState::ROLE_SINGLE);
  }

  ~UserManagerTest() override {
    state->setServerMode(ServerState::Mode::DEFAULT);
    state->setReadOnly(ServerState::API_FALSE);
  }
};

TEST_F(UserManagerTest, unknown_user_will_have_no_access) {
  auth::UserMap userEntryMap;
  um.setAuthInfo(userEntryMap);
  auth::Level authLevel = um.databaseAuthLevel("test", "test", false);
  ASSERT_EQ(authLevel, auth::Level::NONE);
}

TEST_F(UserManagerTest,
       granting_rw_access_on_database_star_will_grant_to_all_databases) {
  auth::UserMap userEntryMap;
  auto testUser = auth::User::newUser("test", "test");
  testUser.grantDatabase("*", auth::Level::RW);
  userEntryMap.emplace("test", testUser);

  um.setAuthInfo(userEntryMap);
  auth::Level authLevel = um.databaseAuthLevel("test", "test", false);
  ASSERT_EQ(authLevel, auth::Level::RW);
}

TEST_F(
    UserManagerTest,
    setting_serverstate_to_readonly_will_make_all_users_effectively_ro_users) {
  auth::UserMap userEntryMap;
  auto testUser = auth::User::newUser("test", "test");
  testUser.grantDatabase("*", auth::Level::RW);
  userEntryMap.emplace("test", testUser);

  state->setReadOnly(ServerState::API_TRUE);

  um.setAuthInfo(userEntryMap);
  auth::Level authLevel = um.databaseAuthLevel("test", "test", false);
  ASSERT_EQ(authLevel, auth::Level::RO);
}

TEST_F(UserManagerTest,
       in_readonly_mode_the_configured_access_level_will_still_be_accessible) {
  auth::UserMap userEntryMap;
  auto testUser = auth::User::newUser("test", "test");
  testUser.grantDatabase("*", auth::Level::RW);
  userEntryMap.emplace("test", testUser);

  state->setReadOnly(ServerState::API_TRUE);

  um.setAuthInfo(userEntryMap);
  auth::Level authLevel =
      um.databaseAuthLevel("test", "test", /*configured*/ true);
  ASSERT_EQ(authLevel, auth::Level::RW);
}

TEST_F(
    UserManagerTest,
    setting_serverstate_to_readonly_will_make_all_users_effective_ro_users_collection_level) {
  auth::UserMap userEntryMap;
  auto testUser = auth::User::newUser("test", "test");
  testUser.grantDatabase("*", auth::Level::RW);
  testUser.grantCollection("test", "test", auth::Level::RW);
  userEntryMap.emplace("test", testUser);

  state->setReadOnly(ServerState::API_TRUE);

  um.setAuthInfo(userEntryMap);
  auth::Level authLevel = um.collectionAuthLevel("test", "test", "test", false);
  ASSERT_EQ(authLevel, auth::Level::RO);
}

TEST_F(
    UserManagerTest,
    in_readonly_mode_the_configured_access_level_will_still_be_accessible_collection_level) {
  auth::UserMap userEntryMap;
  auto testUser = auth::User::newUser("test", "test");
  testUser.grantDatabase("*", auth::Level::RW);
  testUser.grantCollection("test", "test", auth::Level::RW);
  userEntryMap.emplace("test", testUser);

  state->setReadOnly(ServerState::API_TRUE);

  um.setAuthInfo(userEntryMap);
  auth::Level authLevel =
      um.collectionAuthLevel("test", "test", "test", /*configured*/ true);
  ASSERT_EQ(authLevel, auth::Level::RW);
}

// md5 password hashes are no longer supported, so hashing fails; a login
// attempt must then be rejected rather than throw to the caller
TEST_F(UserManagerTest, unsupported_password_method_rejects_credentials) {
  auto doc = velocypack::Parser::fromJson(R"({
    "_key": "123", "_rev": "_iS5yR1W---", "user": "legacy",
    "authData": {"active": true,
                 "simple": {"method": "md5", "salt": "s", "hash": "h"}}})");
  auth::UserMap userEntryMap;
  userEntryMap.emplace("legacy", auth::User::fromDocument(doc->slice()));
  um.setAuthInfo(userEntryMap);

  std::string resolvedUser;
  std::optional<double> tokenValidUntil;
  bool authorized = true;
  EXPECT_NO_THROW(authorized = um.checkCredentials(
                      "legacy", "secret", resolvedUser, tokenValidUntil));
  EXPECT_FALSE(authorized);
  EXPECT_TRUE(resolvedUser.empty());
}

// ---------------------------------------------------------------------------
// Fixture using UserManagerImpl (real DB-backed implementation).
// Used for tests that specifically verify impl behaviour (e.g. early-call
// guard via checkIfUserDataIsAvailable).
// ---------------------------------------------------------------------------
class UserManagerImplTest : public ::testing::Test {
 protected:
  arangodb::application_features::ApplicationServer server;
  TestQueryRegistry queryRegistry;
  ServerState* state;
  auth::UserManagerImpl um;

  UserManagerImplTest()
      : server(nullptr, nullptr), state(ServerState::instance()), um(server) {
    state->setRole(ServerState::ROLE_SINGLE);

    server.addFeature<DatabaseFeature>();
  }

  ~UserManagerImplTest() override {
    state->setServerMode(ServerState::Mode::DEFAULT);
    state->setReadOnly(ServerState::API_FALSE);
  }
};

TEST_F(UserManagerImplTest, usermanager_should_throw_if_called_too_early) {
  // we never start the internal thread
  // so the internal version stays 0 and every call to the following functions
  // should lead to a `TRI_ERROR_STARTING_UP` exception

  using namespace ::testing;

  // functions changing users report the error as a Result so that it is
  // security-logged
  EXPECT_TRUE(um.storeUser(true, "username", "password", true, {})
                  .is(TRI_ERROR_STARTING_UP));
  EXPECT_TRUE(um.enumerateUsers([](auto&) { return true; },
                                auth::UserManager::RetryOnConflict::Yes)
                  .is(TRI_ERROR_STARTING_UP));
  EXPECT_TRUE(um.updateUser(
                    "username", [](auto&) { return Result(); },
                    auth::UserManager::RetryOnConflict::No)
                  .is(TRI_ERROR_STARTING_UP));
  EXPECT_TRUE(um.removeUser("username").is(TRI_ERROR_STARTING_UP));
  EXPECT_TRUE(um.removeAllUsers().is(TRI_ERROR_STARTING_UP));
  EXPECT_THAT(
      [&] { um.accessUser("username", [](auto&) { return Result(); }); },
      Throws<basics::Exception>(
          Property(&basics::Exception::code, TRI_ERROR_STARTING_UP)));
  EXPECT_THAT([&] { um.userExists("username"); },
              Throws<basics::Exception>(
                  Property(&basics::Exception::code, TRI_ERROR_STARTING_UP)));
  EXPECT_THAT([&] { um.serializeUser("username"); },
              Throws<basics::Exception>(
                  Property(&basics::Exception::code, TRI_ERROR_STARTING_UP)));
  EXPECT_THAT([&] { um.databaseAuthLevel("username", "dbname", true); },
              Throws<basics::Exception>(
                  Property(&basics::Exception::code, TRI_ERROR_STARTING_UP)));
  EXPECT_THAT(
      [&] { um.collectionAuthLevel("username", "dbname", "collection", true); },
      Throws<basics::Exception>(
          Property(&basics::Exception::code, TRI_ERROR_STARTING_UP)));
}

// The user cache is never loaded here, so only the attempts which fail before
// the cache is needed can be exercised. They pin the format of the account
// management security log.
class UserManagerImplLoggingTest : public UserManagerImplTest {
 protected:
  UserManagerImplLoggingTest() {
    appender->setLogLevel(Logger::AUTHENTICATION, LogLevel::INFO);
    _testLogger.restart(/*useJson*/ false, appender);
    Logger::AUTHENTICATION.setLogLevel(LogLevel::INFO);
  }
  ~UserManagerImplLoggingTest() override {
    Logger::AUTHENTICATION.setLogLevel(_oldLevel);
  }

  std::vector<std::string> collect() { return appender->take(); }

  LogLevel const _oldLevel = Logger::AUTHENTICATION.level();
  ScopedTestLogger _testLogger;
  std::shared_ptr<CapturingLogAppender> appender =
      std::make_shared<CapturingLogAppender>();
};

TEST_F(UserManagerImplLoggingTest, failed_creation_is_logged) {
  auto res = um.storeUser(/*replace*/ false, "", "password", true,
                          velocypack::Slice::noneSlice());
  EXPECT_TRUE(res.is(TRI_ERROR_USER_INVALID_NAME));
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authentication} "
                           "[arango-security-event-account-management] "
                           "account management: create user '' failed: "
                           "error=1700, reason='invalid user name'\n"});
}

TEST_F(UserManagerImplLoggingTest, failed_replacement_is_logged) {
  auto res = um.storeUser(/*replace*/ true, "", "password", true,
                          velocypack::Slice::noneSlice());
  EXPECT_TRUE(res.is(TRI_ERROR_USER_INVALID_NAME));
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authentication} "
                           "[arango-security-event-account-management] "
                           "account management: replace user '' failed: "
                           "error=1700, reason='invalid user name'\n"});
}

TEST_F(UserManagerImplLoggingTest, failed_update_is_logged) {
  auto res = um.updateUser(
      "", [](auto&) { return Result(); },
      auth::UserManager::RetryOnConflict::No);
  EXPECT_TRUE(res.is(TRI_ERROR_USER_NOT_FOUND));
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authentication} "
                           "[arango-security-event-account-management] "
                           "account management: update user '' failed: "
                           "error=1703, reason='user not found'\n"});
}

TEST_F(UserManagerImplLoggingTest, failed_removal_is_logged) {
  auto res = um.removeUser("root");
  EXPECT_TRUE(res.is(TRI_ERROR_FORBIDDEN));
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authentication} "
                           "[arango-security-event-account-management] "
                           "account management: remove user 'root' failed: "
                           "error=11, reason='forbidden'\n"});
}

namespace {
std::string startingUpLine(std::string_view activity, std::string_view user) {
  return absl::StrCat(
      "{authentication} [arango-security-event-account-management] "
      "account management: ",
      activity, " user '", user,
      "' failed: error=38, reason='Cannot load users because the _users "
      "collection is not yet available'\n");
}
}  // namespace

TEST_F(UserManagerImplLoggingTest, failed_removal_of_empty_name_is_logged) {
  auto res = um.removeUser("");
  EXPECT_TRUE(res.is(TRI_ERROR_USER_NOT_FOUND));
  EXPECT_EQ(collect(), std::vector<std::string>{
                           "{authentication} "
                           "[arango-security-event-account-management] "
                           "account management: remove user '' failed: "
                           "error=1703, reason='user not found'\n"});
}

TEST_F(UserManagerImplLoggingTest, creation_too_early_is_logged) {
  EXPECT_TRUE(um.storeUser(/*replace*/ false, "username", "password", true,
                           velocypack::Slice::noneSlice())
                  .is(TRI_ERROR_STARTING_UP));
  EXPECT_EQ(collect(), std::vector{startingUpLine("create", "username")});
}

TEST_F(UserManagerImplLoggingTest, update_too_early_is_logged) {
  EXPECT_TRUE(um.updateUser(
                    "username", [](auto&) { return Result(); },
                    auth::UserManager::RetryOnConflict::No)
                  .is(TRI_ERROR_STARTING_UP));
  EXPECT_EQ(collect(), std::vector{startingUpLine("update", "username")});
}

TEST_F(UserManagerImplLoggingTest, enumeration_too_early_is_logged) {
  EXPECT_TRUE(um.enumerateUsers([](auto&) { return true; },
                                auth::UserManager::RetryOnConflict::No)
                  .is(TRI_ERROR_STARTING_UP));
  EXPECT_EQ(collect(), std::vector{startingUpLine("update", "*")});
}

TEST_F(UserManagerImplLoggingTest, removal_too_early_is_logged) {
  EXPECT_TRUE(um.removeUser("username").is(TRI_ERROR_STARTING_UP));
  EXPECT_EQ(collect(), std::vector{startingUpLine("remove", "username")});
}

TEST_F(UserManagerImplLoggingTest, removal_of_all_users_too_early_is_logged) {
  EXPECT_TRUE(um.removeAllUsers().is(TRI_ERROR_STARTING_UP));
  EXPECT_EQ(collect(), std::vector{startingUpLine("remove", "*")});
}

}  // namespace arangodb::tests::auth_info_test
