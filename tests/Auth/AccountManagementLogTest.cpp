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

#include "Auth/AccountManagementLog.h"
#include "Logger/LogContext.h"
#include "Logger/LogContextKeys.h"
#include "Logger/LogStructuredParamsAllowList.h"
#include "Mocks/ExecContextFactory.h"
#include "Utils/ExecContext.h"

namespace arangodb::auth {

class AccountManagementLogTest : public ::testing::Test {
 protected:
  // simulates the values a RestHandler puts into the LogContext
  struct RequestScope {
    explicit RequestScope(std::string client, std::string url)
        : entry(LogContext::Current::pushValues(
              LogContext::makeValue()
                  .with<structuredParams::UrlName>(std::move(url))
                  .with<structuredParams::UserName>("ignored")
                  .with<logContextKeyClientAddress>(std::move(client)))) {}
    ~RequestScope() { LogContext::Current::popEntry(entry); }
    LogContext::EntryPtr entry;
  };
};

TEST_F(AccountManagementLogTest, internal_activity_without_request) {
  ExecContextSuperuserScope superuser;
  EXPECT_EQ("actor=internal", describeActivityOrigin());
}

TEST_F(AccountManagementLogTest, user_activity_from_request) {
  auto cec = tests::mocks::makeClassicExecContext("bob", "_system", Level::RW,
                                                  Level::RW);
  ExecContextScope scope(cec.execContext);
  RequestScope request("10.0.0.1:4711", "/_db/_system/_api/user/alice");
  EXPECT_EQ(
      "actor='bob', client=10.0.0.1:4711, url=/_db/_system/_api/user/alice",
      describeActivityOrigin());
}

}  // namespace arangodb::auth
