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

#include "Auth/AccountManagementLog.h"

#include "Basics/Result.h"
#include "Logger/LogContext.h"
#include "Logger/LogContextKeys.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "Logger/LogStructuredParamsAllowList.h"
#include "Logger/Logger.h"
#include "Logger/LoggerStream.h"
#include "Utils/ExecContext.h"

#include <type_traits>

namespace arangodb::auth {
namespace {

std::string describeActor() {
  auto const& exec = ExecContext::current();
  if (!exec.user().empty()) {
    return "actor='" + std::string(exec.user()) + "'";
  }
  return exec.isSuperuser() ? "actor=internal" : "actor=anonymous";
}

}  // namespace

std::string describeActivityOrigin() {
  std::string client;
  std::string url;
  LogContext::current().visit(
      LogContext::OverloadVisitor([&](std::string_view key, auto&& value) {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>,
                                     std::string_view>) {
          if (key == logContextKeyClientAddress) {
            client = value;
          } else if (key == structuredParams::UrlName) {
            url = value;
          }
        }
      }));

  std::string out = describeActor();
  if (!client.empty()) {
    out.append(", client=").append(client);
  }
  if (!url.empty()) {
    out.append(", url=").append(url);
  }
  return out;
}

void logAccountManagement(std::string_view activity, std::string_view user,
                          Result const& result, std::string_view details) {
  std::string_view const separator = details.empty() ? "" : ", ";
  if (result.ok()) {
    LOG_SECURITY("b5bde", INFO, Logger::AUTHENTICATION,
                 LogSecurity::AccountManagement)
        << "account management: " << activity << " user '" << user
        << "' succeeded" << separator << details << ", "
        << describeActivityOrigin();
  } else {
    LOG_SECURITY("ff4bc", INFO, Logger::AUTHENTICATION,
                 LogSecurity::AccountManagement)
        << "account management: " << activity << " user '" << user
        << "' failed: error=" << result.errorNumber() << ", reason='"
        << result.errorMessage() << "'" << separator << details << ", "
        << describeActivityOrigin();
  }
}

}  // namespace arangodb::auth
