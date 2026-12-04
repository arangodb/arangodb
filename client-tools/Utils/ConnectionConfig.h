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

#include "Utils/RenewingJwtToken.h"

#include <fuerte/connection.h>

#include <string>

namespace arangodb {

/**
 * Endpoint, credentials and database to connect with, as the client gave them
 *
 * At most one of jwtToken and jwtSecret is set.
 */
struct ConnectionSettings {
  std::string endpoint;
  std::string username;
  std::string password;
  std::string jwtToken;
  std::string jwtSecret;
  std::string databaseName;
};

/**
 * How the jwt token of a connection is kept fresh
 */
struct TokenRenewal {
  enum class Kind {
    /// basic auth, no auth, or a token without expiry from the jwt secret
    kNone,
    /// a user token from /_open/auth, renewed by logging in again
    kLogin,
    /// the jwt token option, renewed by the client
    kJwtTokenOption,
  };
  Kind kind = Kind::kNone;
  /// token state of kLogin, which logs in with the credentials of the
  /// ConnectionConfig
  JwtTokenState token;
};

/**
 * How a connection is configured
 */
struct ConnectionConfig {
  fuerte::ConnectionBuilder builder;
  TokenRenewal renewal;
  /// whichever of them the authentication mode uses. the database is not
  /// part of the identity: requests name their database, so switching it
  /// keeps the connection
  ConnectionSettings settings;
};

}  // namespace arangodb
