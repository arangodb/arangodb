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

#pragma once

#include "Ssl/AuthInfo.h"
#include "ApplicationFeatures/ApplicationFeature.h"
#include "AuthenticationOptions.h"
#include "Basics/Guarded.h"
#include "Basics/Result.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace arangodb {

namespace auth {
class TokenCache;
class UserManager;

}  // namespace auth

// TODO Should be renamed to AuthFeature, as it handles both authentication and
//      authorization aspects.
//      It also mixes server and client parts of authentication. E.g. the
//      connection pool uses the TokenCache to get a JWT token when creating
//      a connection.
class AuthenticationFeature final
    : public application_features::ApplicationFeature {
 public:
  static constexpr std::string_view name() noexcept { return "Authentication"; }

  explicit AuthenticationFeature(
      application_features::ApplicationServer& server,
      AuthenticationOptions options);
  explicit AuthenticationFeature(
      application_features::ApplicationServer& server);
  ~AuthenticationFeature();

  void prepare() override final;
  void start() override final;
  void stop() override final;
  void unprepare() override final;

  static AuthenticationFeature* instance() noexcept;

  bool isActive() const noexcept;

  bool authenticationUnixSockets() const noexcept;
  bool authenticationSystemOnly() const noexcept;
  std::string_view externalRbacService() const noexcept;
  bool rbacEnabled() const noexcept;

  /// @return Cache to deal with authentication tokens
  auth::TokenCache& tokenCache() const noexcept;

  /// @brief user manager may be null on DBServers and Agency
  /// @return user manager singleton
  auth::UserManager* userManager() const noexcept;

  bool hasUserdefinedJwt() const;
  /// verification only secrets
  auth::AuthInfo jwtSecrets() const;

  /// @brief whether permissions of the external RBAC service are cached
  bool rbacCacheEnabled() const noexcept { return _options.rbacCache; }
  /// @brief lifetime of an item in the RBAC cache, in seconds
  double rbacCacheItemLifetime() const {
    return _options.rbacCacheItemLifetime;
  }
  /// @brief maximal number of items in the RBAC cache
  uint64_t rbacCacheMaxItems() const { return _options.rbacCacheMaxItems; }

  double sessionTimeout() const { return _options.sessionTimeout; }
  double minimalJwtExpiryTime() const { return _options.minimalJwtExpiryTime; }
  double maximalJwtExpiryTime() const { return _options.maximalJwtExpiryTime; }
  double maximalAccessTokenExpiryTime() const {
    return _options.maximalAccessTokenExpiryTime;
  }

  // load secrets from file(s)
  [[nodiscard]] Result loadJwtSecretsFromFile();

#ifdef ARANGODB_USE_GOOGLE_TESTS
  void setUserManager(std::unique_ptr<auth::UserManager>);
#endif  // ARANGODB_USE_GOOGLE_TESTS

 private:
  AuthenticationOptions _options;
  std::unique_ptr<auth::UserManager> _userManager;
  std::unique_ptr<auth::TokenCache> _authCache;

  Guarded<std::optional<auth::AuthInfo>> _authInfo{std::nullopt};

  static std::atomic<AuthenticationFeature*> INSTANCE;
};

}  // namespace arangodb
