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

#include "RestAuthHandler.h"

#include "Auth/TokenCache.h"
#include "Auth/UserManager.h"
#include "Basics/Exceptions.h"
#include "Basics/system-functions.h"
#include "Cluster/ServerState.h"
#include "GeneralServer/AuthenticationFeature.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Logger/LoggerStream.h"
#include "Utils/Events.h"
#include "Ssl/jwt.h"
#include "Utils/ExecContext.h"

#include <velocypack/Builder.h>

#include <format>
#include <Basics/DownCast.h>

using namespace arangodb;
using namespace arangodb::basics;
using namespace arangodb::rest;

RestAuthHandler::RestAuthHandler(
    application_features::ApplicationServer& server, GeneralRequest* request,
    GeneralResponse* response)
    : RestVocbaseBaseHandler(server, request, response) {}

// Mounted at /_open/auth (prefix)
RestStatus RestAuthHandler::execute() {
  auto const type = _request->requestType();
  if (type != rest::RequestType::POST) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return RestStatus::DONE;
  }

  ExecContextSuperuserScope scope;

  if (!AuthenticationFeature::instance()->isActive()) {
    // Since 3.12.6 we actually mount this RestHandler in the case that
    // server authentication is switched off. This is because we need
    // that an `arangosh` can run our tests even in this case by just
    // using username and password. Since from 3.12.6 on we use `/_open/auth`
    // in this case in the client tools, we need to get some positive
    // response, if only with an `invalid` token. If server authentication
    // is switched off, then even that invalid token will be accepted.
    VPackBuilder builder;
    {
      VPackObjectBuilder guard(&builder);
      builder.add("jwt", VPackValue("invalid"));
    }
    generateResult(rest::ResponseCode::OK, builder.slice());
    return RestStatus::DONE;
  }
  auth::UserManager* um = AuthenticationFeature::instance()->userManager();
  if (um == nullptr) {
    std::string msg = "This server does not support users";
    LOG_TOPIC("2e7d4", WARN, Logger::AUTHENTICATION) << msg;
    generateError(rest::ResponseCode::UNAUTHORIZED, TRI_ERROR_HTTP_UNAUTHORIZED,
                  msg);
    return RestStatus::DONE;
  }

  auto const& suffixes = _request->suffixes();

  if (suffixes.size() == 1 && suffixes[0] == "renew") {
    // JWT token renew request
    if (!_request->authenticated() || _request->user().empty() ||
        _request->authenticationMethod() !=
            arangodb::rest::AuthenticationMethod::JWT) {
      generateError(rest::ResponseCode::NOT_FOUND, TRI_ERROR_USER_NOT_FOUND);
    } else {
      VPackBuilder resultBuilder;
      {
        VPackObjectBuilder b(&resultBuilder);
        // only return a new token if the current token is about to expire
        if (_request->tokenExpiry() > 0.0 &&
            _request->tokenExpiry() - TRI_microtime() < 150.0) {
          AuthenticationFeature* af = AuthenticationFeature::instance();
          std::chrono::seconds expiry(
              static_cast<uint64_t>(af->sessionTimeout()));
          resultBuilder.add("jwt",
                            VPackValue(generateJwt(_request->user(), expiry)));
        }
        // otherwise we will send an empty body back. callers must handle
        // this case!
      }

      generateResult(rest::ResponseCode::OK, resultBuilder.slice());
    }
    return RestStatus::DONE;
  }

  bool parseSuccess = false;
  VPackSlice body = this->parseVPackBody(parseSuccess);
  if (!parseSuccess) {  // error already set
    return RestStatus::DONE;
  }

  VPackSlice usernameSlice =
      body.isObject() ? body.get("username") : VPackSlice::noneSlice();
  std::string username =
      usernameSlice.isString() ? usernameSlice.copyString() : std::string{};

  // an exception must still be logged as a failed login attempt. T is given
  // explicitly because issueJwt already returns a ResultT.
  auto issue = [&]() { return issueJwt(*um, body, username); };
  auto result = basics::catchToResultT<decltype(issue)&, IssuedJwt>(issue);

  // DB-servers and agents only see internal traffic, so login attempts are
  // security-relevant only on single servers and coordinators
  bool const logSecurity =
      ServerState::instance()->isSingleServerOrCoordinator();
  auto const& client = _request->connectionInfo().fullClient();
  auto const request = std::format(
      "{} {}", GeneralRequest::translateMethod(_request->requestType()),
      _request->fullUrl());

  if (result.ok()) {
    auto const& issued = result.get();
    events::LoggedIn(*_request, username);
    LOG_SECURITY_IF("a220f", INFO, Logger::AUTHENTICATION,
                    LogSecurity::Authentication, logSecurity)
        << "login succeeded for user '" << issued.user
        << "', JWT issued with expiry time " << issued.expirySeconds
        << "s, client=" << client << ", request=" << request;

    VPackBuilder builder;
    {
      VPackObjectBuilder b(&builder);
      builder.add("jwt", VPackValue(issued.jwt));
    }
    generateResult(rest::ResponseCode::OK, builder.slice());
  } else {
    events::CredentialsBad(*_request, username);
    LOG_SECURITY_IF("a210f", INFO, Logger::AUTHENTICATION,
                    LogSecurity::Authentication | LogSecurity::Violations,
                    logSecurity)
        << "login failed for user '" << username << "': reason='"
        << result.errorMessage() << "', client=" << client
        << ", request=" << request;

    // TRI_ERROR_HTTP_BAD_PARAMETER has no generic mapping to 400
    auto const code = result.is(TRI_ERROR_HTTP_BAD_PARAMETER)
                          ? rest::ResponseCode::BAD
                          : GeneralResponse::responseCode(result.errorNumber());
    generateError(code, result.errorNumber(), result.errorMessage());
  }
  return RestStatus::DONE;
}

ResultT<RestAuthHandler::IssuedJwt> RestAuthHandler::issueJwt(
    auth::UserManager& um, VPackSlice body, std::string const& username) const {
  if (!body.isObject()) {
    return ResultT<IssuedJwt>::error(TRI_ERROR_HTTP_BAD_PARAMETER,
                                     "invalid JSON");
  }

  VPackSlice passwordSlice = body.get("password");
  if (!passwordSlice.isString()) {
    return ResultT<IssuedJwt>::error(TRI_ERROR_HTTP_BAD_PARAMETER,
                                     "invalid JSON");
  }
  std::string password = passwordSlice.copyString();

  AuthenticationFeature* af = AuthenticationFeature::instance();
  double expiryTimeSeconds = af->sessionTimeout();  // default value
  VPackSlice expiryTimeSlice = body.get("expiryTime");
  if (expiryTimeSlice.isNumber()) {
    expiryTimeSeconds = expiryTimeSlice.getNumber<double>();
    if (expiryTimeSeconds < af->minimalJwtExpiryTime()) {
      return ResultT<IssuedJwt>::error(
          TRI_ERROR_HTTP_BAD_PARAMETER,
          std::format(
              "expiryTime is below the minimal allowed value of {} seconds",
              af->minimalJwtExpiryTime()));
    }
    if (expiryTimeSeconds > af->maximalJwtExpiryTime()) {
      return ResultT<IssuedJwt>::error(
          TRI_ERROR_HTTP_BAD_PARAMETER,
          std::format(
              "expiryTime exceeds the maximal allowed value of {} seconds",
              af->maximalJwtExpiryTime()));
    }
  } else if (!expiryTimeSlice.isNone()) {
    return ResultT<IssuedJwt>::error(TRI_ERROR_HTTP_BAD_PARAMETER,
                                     "expiryTime must be a number");
  }

  std::string resolvedUser;
  if (!um.checkCredentials(username, password, resolvedUser)) {
    // mop: rfc 2616 10.4.2 (if credentials wrong 401)
    return ResultT<IssuedJwt>::error(TRI_ERROR_HTTP_UNAUTHORIZED,
                                     "Wrong credentials");
  }

  std::chrono::seconds expiry(static_cast<uint64_t>(expiryTimeSeconds));
  std::string jwt = generateJwt(resolvedUser, expiry);
  return IssuedJwt{.user = std::move(resolvedUser),
                   .jwt = std::move(jwt),
                   .expirySeconds = expiryTimeSeconds};
}

async<RestHandler::AuthenticationGrant>
RestAuthHandler::checkUserAuthentication() const {
  co_return AuthenticationGrant::GRANTED;
}

std::string RestAuthHandler::generateJwt(
    std::string const& username, std::chrono::seconds expiryTime) const {
  AuthenticationFeature* af = AuthenticationFeature::instance();
  TRI_ASSERT(af != nullptr);
  return auth::generateUserToken(af->tokenCache().jwtSecret(), username,
                                 expiryTime);
}
