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

#pragma once

#include <string>
#include <string_view>

namespace arangodb {
class Result;
}

namespace arangodb::auth {

// Who triggered the current account management activity, and from where:
// the actor is taken from the current ExecContext, the client address and
// URL of the triggering request from the LogContext, into which the
// RestHandler puts them. Activities without a request (e.g. bootstrap or
// upgrade) have no client and URL.
std::string describeActivityOrigin();

// Writes a security log entry for an account management activity on `user`,
// successful or not. `details` must never contain secrets.
void logAccountManagement(std::string_view activity, std::string_view user,
                          Result const& result, std::string_view details);

}  // namespace arangodb::auth
