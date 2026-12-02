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

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include "Shell/ClientFeatureOptions.h"
#include "Shell/ShellConsoleFeature.h"
#include "Utils/BackgroundJwtRenewal.h"
#include "Utils/RenewingJwtToken.h"
#include "ApplicationFeatures/ApplicationServer.h"
#include "ApplicationFeatures/CommunicationFeaturePhase.h"
#include "ApplicationFeatures/GreetingsFeaturePhase.h"
#include "ApplicationFeatures/HttpEndpointProvider.h"
#include "Basics/ReadWriteLock.h"

namespace arangodb {

using application_features::ApplicationServer;
using application_features::CommunicationFeaturePhase;
using application_features::GreetingsFeaturePhase;

class Endpoint;

namespace httpclient {

class GeneralClientConnection;
class SimpleHttpClient;
struct SimpleHttpClientParams;

}  // namespace httpclient

/**
 * The token request ClientFeature POSTs to the server
 */
enum class TokenRequest {
  /// POST /_open/auth with credentials
  kAuthenticate,
  /// POST /_open/auth/renew with the current token
  kRenew,
};

class ClientFeature final : public HttpEndpointProvider {
 public:
  constexpr static std::string_view name() noexcept { return "Client"; }

  ClientFeature(ApplicationServer& server);
  ClientFeature(ApplicationServer& server, ClientFeatureOptions options);

  void prepare() override;
  void start() override;
  void stop() override;

  std::string databaseName() const;
  void setDatabaseName(std::string_view databaseName);
  // get single endpoint. used by client tools that can handle only one endpoint
  std::string endpoint() const;
  // set single endpoint
  void setEndpoint(std::string_view value);

  /// the user requests are authenticated as: the user of a --server.jwt-token
  /// if it names one, otherwise --server.username
  std::string username() const;
  void setUsername(std::string_view value);

  std::string password() const;
  void setPassword(std::string_view value);

  std::string jwtSecret() const;
  void setJwtSecret(std::string_view jwtSecret);

  /// the token passed via --server.jwt-token; once the feature has started
  /// it is renewed in the background, so callers must re-read it
  std::string jwtToken() const;
  void setJwtToken(std::string_view jwtToken);

  double connectionTimeout() const noexcept;
  double requestTimeout() const noexcept;
  void requestTimeout(double value) noexcept;
  uint64_t maxPacketSize() const noexcept;
  uint64_t sslProtocol() const noexcept;
  bool askJwtSecret() const noexcept;
  bool forceJson() const noexcept;
  void setForceJson(bool value) noexcept;
  void setRetries(size_t retries) noexcept;
  void setWarn(bool warn) noexcept;
  bool getWarn() const noexcept;
  void setWarnConnect(bool warnConnect) noexcept;
  bool getWarnConnect() const noexcept;
  void setCompressTransfer(bool value) noexcept;
  bool compressTransfer() const noexcept;
  uint64_t compressRequestThreshold() const noexcept;
  double jwtRenewalThreshold() const noexcept;
  /// also applies to the renewal of a token passed via --server.jwt-token
  void setJwtRenewalThreshold(double value);

  std::unique_ptr<httpclient::GeneralClientConnection> createConnection(
      std::string const& definition);
  std::unique_ptr<httpclient::SimpleHttpClient> createHttpClient(
      size_t threadNumber = 0, bool suppressError = false) const;
  std::unique_ptr<httpclient::SimpleHttpClient> createHttpClient(
      std::string const& definition, bool suppressError = false) const;
  std::unique_ptr<httpclient::SimpleHttpClient> createHttpClient(
      std::string const& definition, httpclient::SimpleHttpClientParams const&,
      bool suppressError = false) const;
  std::vector<std::string> httpEndpoints() override;

  CommunicationFeaturePhase& getCommFeaturePhase() { return _comm; }

  ApplicationServer& server() const noexcept;

  static std::string buildConnectedMessage(
      std::string_view endpointSpecification, std::string_view version,
      std::string_view role, std::string_view mode,
      std::string_view databaseName, std::string_view user);

  static int runMain(
      int argc, char* argv[],
      std::function<int(int argc, char* argv[])> const& mainFunc);

 private:
  ClientFeature(ApplicationServer& server, CommunicationFeaturePhase& comm,
                std::type_index registration, ClientFeatureOptions options);

  void readPassword();
  void readJwtSecret();
  void readJwtToken();
  void loadJwtSecretFile();

  /**
   * Parameters shared by all clients: timeouts, warnings, compression
   */
  httpclient::SimpleHttpClientParams defaultHttpClientParams() const;

  /**
   * Client without authentication, location rewriter or token provider
   */
  std::unique_ptr<httpclient::SimpleHttpClient> createBareHttpClient(
      std::string const& definition,
      httpclient::SimpleHttpClientParams const& params,
      bool suppressError) const;

  /**
   * POSTs the request to /_open/auth or /_open/auth/renew and interprets the
   * reply
   */
  TokenOutcome postForToken(
      TokenRequest request, std::string const& body,
      std::unordered_map<std::string, std::string> const& headers) const;

  /**
   * POSTs /_open/auth with the configured username and password
   */
  TokenOutcome authenticateViaOpenAuth() const;

  /**
   * POSTs /_open/auth/renew authenticated with the given token
   */
  TokenOutcome renewJwtViaOpenAuth(JwtToken const& token) const;

  /**
   * --server.jwt-renewal-threshold as a duration
   */
  JwtClock::duration renewalThreshold() const;

  /**
   * Whether to exchange the configured credentials for a JWT at startup
   */
  bool shouldLoginViaOpenAuth() const;

  ClientFeatureOptions _options;

  CommunicationFeaturePhase& _comm;
  ShellConsoleFeature* _console;

  basics::ReadWriteLock mutable _settingsLock;

  std::string _jwtSecret;
  /// set when a token was passed via --server.jwt-token; shared by all clients
  /// created by this feature, so every worker thread sees a renewed token
  std::shared_ptr<RenewingJwtToken> _renewingJwtToken;
  /// renews _renewingJwtToken even while no requests are sent
  std::unique_ptr<BackgroundJwtRenewal> _jwtRenewal;
  size_t _retries;

  bool _warn;
  bool _warnConnect;
};

}  // namespace arangodb
