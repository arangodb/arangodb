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

#include <velocypack/Slice.h>

#include <optional>
#include <string>

namespace arangodb::auth {

class User;

// Human-readable descriptions of user accounts for the security log
// (account management). They never contain secrets such as passwords,
// password hashes or salts.
//
// Database and collection permissions and access tokens are ignored: they
// are switched off under RBAC, which FedRAMP deployments always use.
// Every other attribute of the stored user document is compared, so that
// attributes added to it later are reported without further changes here.

// Describes the attributes of a newly created user.
std::string describeNewUser(User const& user);

// Describes what differs between two states of the same user, or nullopt if
// no relevant attribute differs.
std::optional<std::string> describeUserChange(User const& before,
                                              User const& after);

// The same for two stored user documents, as User::toVPackBuilder builds
// them.
std::optional<std::string> describeUserDocumentChange(velocypack::Slice before,
                                                      velocypack::Slice after);

}  // namespace arangodb::auth
