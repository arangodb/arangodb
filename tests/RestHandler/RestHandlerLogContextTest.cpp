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

#include "RestHandler/RestBaseHandler.h"
#include "IResearch/RestHandlerMock.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Mocks/Servers.h"
#include "Mocks/TestLogger.h"

using namespace arangodb;

namespace {
// the authorization checks run before execute(); RBAC logs its cache hits
// from there, so these log messages must carry the request context too
class AuthorizationCheckLoggingHandler : public RestBaseHandler {
 public:
  using RestBaseHandler::RestBaseHandler;

  char const* name() const override {
    return "AuthorizationCheckLoggingHandler";
  }
  RequestLane lane() const override { return RequestLane::CLIENT_FAST; }
  RestStatus execute() override { return RestStatus::DONE; }

 protected:
  async<AuthenticationGrant> checkUserAuthentication() const override {
    co_return AuthenticationGrant::GRANTED;
  }
  async<Result> checkApiVersionAccess() const override {
    LOG_SECURITY("0c7e1", DEBUG, Logger::AUTHORIZATION,
                 LogSecurity::AccessControl)
        << "api version check";
    co_return Result{};
  }
  async<Result> checkDatabaseAccess() const override {
    LOG_SECURITY("0c7e2", DEBUG, Logger::AUTHORIZATION,
                 LogSecurity::AccessControl)
        << "database check";
    co_return Result{};
  }
};

class RestHandlerLogContextTest : public ::testing::Test {
 protected:
  RestHandlerLogContextTest() {
    appender->setLogLevel(Logger::AUTHORIZATION, LogLevel::DEBUG);
    _testLogger.restart(/*useJson*/ false, appender);
    // set after the server is constructed, as starting it resets log levels
    Logger::AUTHORIZATION.setLogLevel(LogLevel::DEBUG);
  }
  ~RestHandlerLogContextTest() override {
    Logger::AUTHORIZATION.setLogLevel(_oldLevel);
  }

  tests::mocks::MockRestServer server;
  LogLevel const _oldLevel = Logger::AUTHORIZATION.level();
  tests::ScopedTestLogger _testLogger;
  std::shared_ptr<tests::CapturingLogAppender> appender =
      std::make_shared<tests::CapturingLogAppender>();
};
}  // namespace

TEST_F(RestHandlerLogContextTest,
       authorization_checks_log_with_request_context) {
  auto request =
      std::make_unique<GeneralRequestMock>(server.getSystemDatabase());
  request->setFullUrl("/_api/version?probe=1");
  request->setUser("alice");
  auto handler = std::make_shared<AuthorizationCheckLoggingHandler>(
      server.server(), request.release(), new GeneralResponseMock());

  handler->runHandler([](rest::RestHandler*) {});

  EXPECT_EQ(appender->take(),
            (std::vector<std::string>{
                "{authorization} [arango-security-event-access-control] "
                "[url: /_api/version?probe=1] [username: alice] "
                "api version check\n",
                "{authorization} [arango-security-event-access-control] "
                "[url: /_api/version?probe=1] [username: alice] "
                "database check\n"}));
}
