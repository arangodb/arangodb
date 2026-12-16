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

#include "AuthenticationOptionsProvider.h"

#include "Basics/application-exit.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "ProgramOptions/Parameters.h"
#include "ProgramOptions/ProgramOptions.h"

#include <array>
#include <limits>
#include <ranges>
#include <string>

namespace arangodb {

using namespace arangodb::options;

void AuthenticationOptionsProvider::declareOptionsImpl(
    std::shared_ptr<ProgramOptions> opts, AuthenticationOptions& options) {
  opts->addObsoleteOption(
      "server.disable-authentication",
      "Whether to use authentication for all client requests.", false);
  opts->addObsoleteOption(
      "server.disable-authentication-unix-sockets",
      "Whether to use authentication for requests via UNIX domain sockets.",
      false);
  opts->addOldOption("server.authenticate-system-only",
                     "server.authentication-system-only");

  opts->addOption("--server.authentication",
                  "Whether to use authentication for all client requests.",
                  new BooleanParameter(&options.active))
      .setLongDescription(R"(You can set this option to `false` to turn off
authentication on the server-side, so that all clients can execute any action
without authorization and privilege checks. You should only do this if you bind
the server to `localhost` to not expose it to the public internet)");

  opts->addOption("--server.authentication-timeout",
                  "The timeout for the authentication cache "
                  "(in seconds, 0 = indefinitely).",
                  new DoubleParameter(&options.authenticationTimeout));

  opts->addOption(
          "--server.session-timeout",
          "The lifetime for tokens (in seconds) that can be obtained from "
          "the `POST /_open/auth` endpoint. Used by the web interface "
          "for JWT-based sessions.",
          new DoubleParameter(&options.sessionTimeout, /*base*/ 1.0,
                              /*minValue*/ 1.0,
                              /*maxValue*/ std::numeric_limits<double>::max(),
                              /*minInclusive*/ false),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle))
      .setIntroducedIn(30900)
      .setLongDescription(R"(The web interface uses JWT for authentication.
However, the session are renewed automatically as long as you regularly interact
with the web interface in your browser. You are not logged out while actively
using it.)");

  opts->addOption(
          "--auth.minimal-jwt-expiry-time",
          "The minimal expiry time (in seconds) allowed for JWT tokens "
          "requested via the `POST /_open/auth` endpoint.",
          new DoubleParameter(&options.minimalJwtExpiryTime, /*base*/ 1.0,
                              /*minValue*/ 1.0,
                              /*maxValue*/ std::numeric_limits<double>::max(),
                              /*minInclusive*/ false),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle))
      .setIntroducedIn(31206)
      .setLongDescription(R"(This option sets the minimum lifetime that can be
requested for JWT tokens via the `expiryTime` parameter in the `POST /_open/auth`
endpoint. Requests with expiry times below this value will be rejected.)");

  opts->addOption(
          "--auth.maximal-jwt-expiry-time",
          "The maximal expiry time (in seconds) allowed for JWT tokens "
          "requested via the `POST /_open/auth` endpoint.",
          new DoubleParameter(&options.maximalJwtExpiryTime, /*base*/ 1.0,
                              /*minValue*/ 1.0,
                              /*maxValue*/ std::numeric_limits<double>::max(),
                              /*minInclusive*/ false),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle))
      .setIntroducedIn(31206)
      .setLongDescription(R"(This option sets the maximum lifetime that can be
requested for JWT tokens via the `expiryTime` parameter in the `POST /_open/auth`
endpoint. Requests with expiry times above this value will be rejected.)");

  opts->addOption(
          "--auth.maximal-access-token-expiry-time",
          "The maximal expiry time (in seconds) allowed for personal access "
          "tokens requested via the `POST /_api/token/{user}` endpoint.",
          new DoubleParameter(&options.maximalAccessTokenExpiryTime,
                              /*base*/ 1.0,
                              /*minValue*/ 1.0,
                              /*maxValue*/ std::numeric_limits<double>::max(),
                              /*minInclusive*/ false),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle))
      .setIntroducedIn(31210)
      .setLongDescription(R"(This option sets the maximum lifetime that can be
requested for a personal access token via the `valid_until` parameter in the
`POST /_api/token/{user}` endpoint. If a request specifies a `valid_until`
further in the future than this maximum allows, it is silently capped to the
moment of the request plus this option's value.)");

  opts->addOption("--server.external-rbac-service",
                  "Enable role-based access control (RBAC) and set the "
                  "external RBAC service endpoint "
                  "(empty string = RBAC disabled). "
                  "Requires the Arango Contextual Data Platform.",
                  new StringParameter(&options.externalRbacService),
                  arangodb::options::makeFlags(
                      arangodb::options::Flags::DefaultNoComponents,
                      arangodb::options::Flags::OnCoordinator,
                      arangodb::options::Flags::OnSingle,
                      arangodb::options::Flags::Uncommon,
                      arangodb::options::Flags::Experimental))
      .setIntroducedIn(31208)
      .setLongDescription(
          R"(Specify the HTTP or HTTPS endpoint of an external RBAC
authorization service for use by Coordinators and single servers.
This service is provided by the Arango Contextual Data Platform, and you cannot
use RBAC if you run ArangoDB standalone.

- When set to a non-empty string, all requests use role-based access control
  (RBAC) via the specified service for authorization decisions.

- When set to an empty string, RBAC is disabled and instead the classic
  permission system is used.)");

  opts->addOption(
          "--server.rbac-cache",
          "Whether to cache the permissions received from the external RBAC "
          "service.",
          new BooleanParameter(&options.rbacCache),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle,
              arangodb::options::Flags::Uncommon,
              arangodb::options::Flags::Experimental))
      .setIntroducedIn(31215)
      .setLongDescription(R"(If role-based access control (RBAC) is enabled via
`--server.external-rbac-service`, the server caches the permissions it receives
from the external RBAC service by default. This reduces the number of requests
to the external RBAC service, but it takes up to
`--server.rbac-cache-item-lifetime` seconds until changed permissions become
effective.

Set this option to `false` to switch the cache off. The server then asks the
external RBAC service for every permission check, and the other
`--server.rbac-cache-*` options have no effect.)");

  opts->addOption(
          "--server.rbac-cache-item-lifetime",
          "The time (in seconds) for which a permission received from the "
          "external RBAC service is cached.",
          new DoubleParameter(&options.rbacCacheItemLifetime, /*base*/ 1.0,
                              /*minValue*/ 0.0,
                              /*maxValue*/ std::numeric_limits<double>::max(),
                              /*minInclusive*/ false),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle,
              arangodb::options::Flags::Uncommon,
              arangodb::options::Flags::Experimental))
      .setIntroducedIn(31215)
      .setLongDescription(R"(If role-based access control (RBAC) is enabled via
`--server.external-rbac-service`, the server caches the permissions it receives
from the external RBAC service. A cached permission is used for this amount of
time. Afterwards, the server asks the external RBAC service again.

Cached permissions that are still in use late in their lifetime are refreshed
in the background before they expire.

A higher value reduces the number of requests to the external RBAC service, but
it takes longer until changed permissions become effective.)");

  opts->addOption(
          "--server.rbac-cache-max-items",
          "The maximum number of permissions of the external RBAC service "
          "that are cached at the same time.",
          new UInt64Parameter(&options.rbacCacheMaxItems, /*base*/ 1,
                              /*minValue*/ 1),
          arangodb::options::makeFlags(
              arangodb::options::Flags::DefaultNoComponents,
              arangodb::options::Flags::OnCoordinator,
              arangodb::options::Flags::OnSingle,
              arangodb::options::Flags::Uncommon,
              arangodb::options::Flags::Experimental))
      .setIntroducedIn(31215)
      .setLongDescription(R"(This option limits the memory usage of the cache
for permissions of the external RBAC service. One cached permission belongs to
one combination of access token, action, and resource, and it needs roughly the
size of the access token in memory.

When the cache is full, further permissions are not cached until cached
permissions expire (see `--server.rbac-cache-item-lifetime`). The server asks
the external RBAC service for every permission check that is not cached.)");

  opts->addObsoleteOption(
      "--server.local-authentication",
      "Whether to use ArangoDB's built-in authentication system.", false);

  opts->addOption("--server.authentication-system-only",
                  "Use HTTP authentication only for requests to /_api and "
                  "/_admin endpoints.",
                  new BooleanParameter(&options.authenticationSystemOnly))
      .setLongDescription(R"(If you set this option to `true`, then HTTP
authentication is only required for requests going to URLs starting with `/_`,
but not for other endpoints. You can thus use this option to expose custom APIs
of Foxx microservices without HTTP authentication to the outside world, but
prevent unauthorized access of ArangoDB APIs and the admin interface.

Note that checking the URL is performed after any database name prefix has been
removed. That means, if the request URL is `/_db/_system/myapp/myaction`, the
URL `/myapp/myaction` is checked for the `/_` prefix.

Authentication still needs to be enabled for the server via
`--server.authentication` in order for HTTP authentication to be forced for the
ArangoDB APIs and the web interface. Only setting
`--server.authentication-system-only` is not enough.)");

#ifdef ARANGODB_HAVE_DOMAIN_SOCKETS
  opts->addOption(
          "--server.authentication-unix-sockets",
          "Whether to use authentication for requests via UNIX domain sockets.",
          new BooleanParameter(&options.authenticationUnixSockets),
          arangodb::options::makeFlags())
      .setLongDescription(R"(If you set this option to `false`, authentication
for requests coming in via UNIX domain sockets is turned off on the server-side.
Clients located on the same host as the ArangoDB server can use UNIX domain
sockets to connect to the server without authentication. Requests coming in by
other means (e.g. TCP/IP) are not affected by this option.)");
#endif

  opts->addOption("--server.jwt-secret",
                  "The secret to use when doing JWT authentication.",
                  new StringParameter(&options.jwtSecretProgramOption))
      .setDeprecatedIn(30322)
      .setDeprecatedIn(30402);

  opts->addOption("--server.jwt-secret-keyfile",
                  "A file containing the JWT secret to use when doing JWT "
                  "authentication.",
                  new StringParameter(&options.jwtSecretKeyfileProgramOption))
      .setLongDescription(R"(ArangoDB uses JSON Web Tokens to authenticate
requests. Using this option lets you specify a JWT secret stored in a file.
A raw secret (not a PEM-encoded key) must be at most 64 bytes long. Use at
least 32 bytes, as RFC 7518 requires for HS256 signatures. Later versions of
ArangoDB reject shorter secrets.

**Warning**: Avoid whitespace characters in the secret because they may get
trimmed, leading to authentication problems:
- Character Tabulation (`\t`, U+0009)
- End of Line (`\n`, U+000A)
- Line Tabulation (`\v`, U+000B)
- Form Feed (`\f`, U+000C)
- Carriage Return (`\r`, U+000D)
- Space (U+0020)
- Next Line (U+0085)
- No-Break Space (U+00A0)

In single server setups, ArangoDB generates a secret if none is specified.

In cluster deployments which have authentication enabled, a secret must
be set consistently across all cluster nodes so they can talk to each other.

ArangoDB also supports an `--server.jwt-secret` option to pass the secret
directly (without a file). However, this is discouraged for security
reasons.

You can reload JWT secrets from disk without restarting the server or the nodes
of a cluster deployment via the `POST /_admin/server/jwt` HTTP API endpoint.
You can use this feature to roll out new JWT secrets throughout a cluster.)");

  opts->addOption(
          "--server.jwt-secret-folder",
          "A folder containing one or more JWT secret files to use for JWT "
          "authentication.",
          new StringParameter(&options.jwtSecretFolderProgramOption))
      .setLongDescription(R"(The server reads JWT secrets from every file in
the configured folder.

Files are sorted lexicographically by name.
The following entries are ignored: hidden files (names starting with `.`),
files ending in `.tmp`, and anything that is not a regular file, such as
subfolders, sockets, devices, or named pipes. Symbolic links are followed and
are only used if they point to a regular file.

- **First remaining file = active secret.** Signs new tokens and verifies
  incoming ones.
- **Every other file = passive secret.** Verifies only, never signs.

A token is accepted if *any* secret verifies it. This allows zero-downtime
rotation: keep the old secret in the folder as a passive secret so existing
tokens stay valid, and put the new one first so it takes over signing
(e.g. name the files like `01-current`, `02-previous` to control the order).

To reload the JWT secrets from disk without restarting, call the
`POST /_admin/server/jwt` HTTP API endpoint. This lets you roll out new
JWT secrets throughout a cluster.

**File contents:**

Each file is either a PEM-encoded key or raw bytes; the server decides by
inspecting the content.

| File contains | As active secret | As passive secret |
|---|---|---|
| PEM public/private key pair | Signs with the private key, verifies with the public key | Verifies with the public key |
| PEM public key only | ⚠️ Cannot sign — server starts but can't issue tokens | Verifies with the public key |
| PEM with no usable key | Error | Error |
| Anything else | Raw bytes used as an HMAC secret; signs and verifies | Raw bytes used as an HMAC secret; verifies |

A raw secret must be at most 64 bytes long. If any file in the folder doesn't
meet this requirement, loading the secrets fails. Use at least 32 bytes, as
RFC 7518 requires for HS256 signatures. Later versions of ArangoDB reject
shorter secrets.)");
}

void AuthenticationOptionsProvider::validateOptionsImpl(
    std::shared_ptr<ProgramOptions> opts, AuthenticationOptions& options) {
  if (!options.jwtSecretKeyfileProgramOption.empty() &&
      !options.jwtSecretFolderProgramOption.empty()) {
    LOG_TOPIC("d3515", FATAL, Logger::STARTUP)
        << "please specify either '--server.jwt-"
           "secret-keyfile' or '--server.jwt-secret-folder' but not both.";
    FATAL_ERROR_EXIT();
  }

  if (opts->processingResult().touched("server.jwt-secret")) {
    LOG_TOPIC("1aaae", WARN, arangodb::Logger::AUTHENTICATION)
        << "--server.jwt-secret is insecure. Use --server.jwt-secret-keyfile "
           "instead.";
  }

  if (options.minimalJwtExpiryTime > options.maximalJwtExpiryTime) {
    LOG_TOPIC("a4b5c", FATAL, Logger::STARTUP)
        << "--auth.minimal-jwt-expiry-time (" << options.minimalJwtExpiryTime
        << ") must not be greater than --auth.maximal-jwt-expiry-time ("
        << options.maximalJwtExpiryTime << ")";
    FATAL_ERROR_EXIT();
  }

  if (!options.externalRbacService.empty()) {
    if (!options.externalRbacService.starts_with("http://") &&
        !options.externalRbacService.starts_with("https://")) {
      LOG_TOPIC("1aaaf", FATAL, arangodb::Logger::AUTHENTICATION)
          << "--server.external-rbac-service must start with http:// or "
             "https://";
      FATAL_ERROR_EXIT();
    }
    if (!options.rbacCache) {
      for (auto const& optionName :
           std::array<std::string, 2>{"--server.rbac-cache-item-lifetime",
                                      "--server.rbac-cache-max-items"} |
               std::views::filter([&](auto const& name) {
                 return opts->processingResult().touched(name);
               })) {
        LOG_TOPIC("e19c6", WARN, arangodb::Logger::AUTHENTICATION)
            << "Setting value of '" << optionName
            << "' has no effect when '--server.rbac-cache' is false";
      }
    }
  } else {
    for (auto const& optionName :
         std::array<std::string, 3>{"--server.rbac-cache",
                                    "--server.rbac-cache-item-lifetime",
                                    "--server.rbac-cache-max-items"} |
             std::views::filter([&](auto const& name) {
               return opts->processingResult().touched(name);
             })) {
      LOG_TOPIC("7b2e4", WARN, arangodb::Logger::AUTHENTICATION)
          << "Setting value of '" << optionName
          << "' has no effect when '--server.external-rbac-service' is not "
             "set";
    }
  }
}

}  // namespace arangodb
