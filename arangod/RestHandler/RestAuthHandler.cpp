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
#include "Basics/ResultT.h"
#include "Basics/system-functions.h"
#include "Cluster/ServerState.h"
#include "GeneralServer/AuthenticationFeature.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Logger/LoggerStream.h"
#include "Utils/Events.h"
#include "Utils/ExecContext.h"

#include <velocypack/Builder.h>

#include <chrono>
#include <format>
#include <string>
#include <Basics/DownCast.h>

namespace arangodb {

using namespace arangodb::basics;
using namespace arangodb::rest;

ResultT<LoginRequest> parseLoginRequest(VPackSlice body,
                                        JwtExpiryLimits limits) {
  if (!body.isObject()) {
    return ResultT<LoginRequest>::error(TRI_ERROR_HTTP_BAD_PARAMETER,
                                        "invalid JSON");
  }

  VPackSlice passwordSlice = body.get("password");
  if (!passwordSlice.isString()) {
    return ResultT<LoginRequest>::error(TRI_ERROR_HTTP_BAD_PARAMETER,
                                        "invalid JSON");
  }

  double expirySeconds = limits.defaultSeconds;
  VPackSlice expiryTimeSlice = body.get("expiryTime");
  if (expiryTimeSlice.isNumber()) {
    expirySeconds = expiryTimeSlice.getNumber<double>();
    if (expirySeconds < limits.minSeconds) {
      return ResultT<LoginRequest>::error(
          TRI_ERROR_HTTP_BAD_PARAMETER,
          std::format(
              "expiryTime is below the minimal allowed value of {} seconds",
              limits.minSeconds));
    }
    if (expirySeconds > limits.maxSeconds) {
      return ResultT<LoginRequest>::error(
          TRI_ERROR_HTTP_BAD_PARAMETER,
          std::format(
              "expiryTime exceeds the maximal allowed value of {} seconds",
              limits.maxSeconds));
    }
  } else if (!expiryTimeSlice.isNone()) {
    return ResultT<LoginRequest>::error(TRI_ERROR_HTTP_BAD_PARAMETER,
                                        "expiryTime must be a number");
  }

  VPackSlice usernameSlice = body.get("username");
  return LoginRequest{.username = usernameSlice.isString()
                                      ? usernameSlice.copyString()
                                      : std::string{},
                      .password = passwordSlice.copyString(),
                      .expirySeconds = expirySeconds};
}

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
  // users exist only on single servers and coordinators. this handler is
  // mounted on all roles nevertheless, because arangosh relies on getting a
  // reply here. requests to other roles must not be logged as logins.
  if (!ServerState::instance()->isSingleServerOrCoordinator()) {
    // only cluster-internal traffic reaches these roles, so a login attempt
    // here is an anomaly.
    LOG_SECURITY("4f1d7", WARN, Logger::AUTHENTICATION,
                 LogSecurity::Authentication | LogSecurity::Violations)
        << "login attempt via /_open/auth on server with role "
        << ServerState::roleToString(ServerState::instance()->getRole())
        << ", which does not support users";
    generateError(rest::ResponseCode::UNAUTHORIZED, TRI_ERROR_HTTP_UNAUTHORIZED,
                  "This server does not support users");
    return RestStatus::DONE;
  }

  auto const& suffixes = _request->suffixes();

  if (suffixes.size() == 1 && suffixes[0] == "renew") {
    // JWT token renew request
    if (!_request->authenticated() || _request->user().empty() ||
        _request->authenticationMethod() != rest::AuthenticationMethod::JWT) {
      if (_request->authenticationMethod() != rest::AuthenticationMethod::JWT) {
        LOG_SECURITY("a231f", WARN, Logger::AUTHENTICATION,
                     LogSecurity::Authentication | LogSecurity::Violations)
            << "JWT renewal denied: request uses "
            << (_request->authenticationMethod() ==
                        rest::AuthenticationMethod::BASIC
                    ? "basic authentication"
                    : "no authentication")
            << " instead of a JWT";
      } else if (!_request->authenticated()) {
        // routine if the JWT has expired. any other verification failure has
        // already been reported as a violation by CommTask.
        LOG_SECURITY("a230f", INFO, Logger::AUTHENTICATION,
                     LogSecurity::Authentication)
            << "JWT renewal denied: JWT is not valid";
      } else {
        // e.g. a superuser JWT, which has no user and must not be renewed
        LOG_SECURITY("852be", WARN, Logger::AUTHENTICATION,
                     LogSecurity::Authentication | LogSecurity::Violations)
            << "JWT renewal denied: JWT does not belong to a user";
      }
      generateError(rest::ResponseCode::NOT_FOUND, TRI_ERROR_USER_NOT_FOUND);
    } else {
      VPackBuilder resultBuilder;
      {
        VPackObjectBuilder b(&resultBuilder);
        // only return a new token if the current token is about to expire
        if (_request->tokenExpiry() > 0.0 &&
            _request->tokenExpiry() - TRI_microtime() < 150.0) {
          AuthenticationFeature* af = AuthenticationFeature::instance();
          LOG_SECURITY("a240f", INFO, Logger::AUTHENTICATION,
                       LogSecurity::Authentication)
              << "JWT renewed for user '" << _request->user()
              << "' with expiry time " << af->sessionTimeout() << "s";
          std::chrono::seconds expiry(
              static_cast<uint64_t>(af->sessionTimeout()));
          resultBuilder.add("jwt", VPackValue(auth::generateUserToken(
                                       af->tokenCache().jwtSecret(),
                                       _request->user(), expiry)));
        } else {
          // we will send an empty body back. callers must handle this case!
          LOG_SECURITY("a250f", DEBUG, Logger::AUTHENTICATION,
                       LogSecurity::Authentication)
              << "JWT renewal requested by user '" << _request->user()
              << "', but the current token is not about to expire";
        }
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

  AuthenticationFeature* af = AuthenticationFeature::instance();
  // a malformed request is no login attempt with credentials, so it is not
  // reported as failed login. it is still unusual for a legitimate client.
  auto login =
      parseLoginRequest(body, {.defaultSeconds = af->sessionTimeout(),
                               .minSeconds = af->minimalJwtExpiryTime(),
                               .maxSeconds = af->maximalJwtExpiryTime()});
  if (login.fail()) {
    LOG_SECURITY("d3ecc", WARN, Logger::AUTHENTICATION,
                 LogSecurity::Authentication | LogSecurity::Violations)
        << "invalid login request: " << login.errorMessage();
    generateError(rest::ResponseCode::BAD, login.errorNumber(),
                  login.errorMessage());
    return RestStatus::DONE;
  }

  auth::UserManager* um = af->userManager();
  // we should only get here on single server and coordinator
  // those roles must have a valid UserManager instance
  ADB_PROD_ASSERT(um != nullptr);

  // can differ from the given user name, e.g. when logging in with an
  // access token
  std::string resolvedUser;
  if (!um->checkCredentials(login->username, login->password, resolvedUser)) {
    events::CredentialsBad(*_request, login->username);
    // mop: rfc 2616 10.4.2 (if credentials wrong 401)
    generateError(rest::ResponseCode::UNAUTHORIZED, TRI_ERROR_HTTP_UNAUTHORIZED,
                  "Wrong credentials");
    return RestStatus::DONE;
  }

  events::LoggedIn(*_request, login->username, resolvedUser,
                   login->expirySeconds);
  std::chrono::seconds expiry(static_cast<uint64_t>(login->expirySeconds));
  VPackBuilder builder;
  {
    VPackObjectBuilder b(&builder);
    builder.add("jwt",
                VPackValue(auth::generateUserToken(af->tokenCache().jwtSecret(),
                                                   resolvedUser, expiry)));
  }
  generateResult(rest::ResponseCode::OK, builder.slice());
  return RestStatus::DONE;
}

async<RestHandler::AuthenticationGrant>
RestAuthHandler::checkUserAuthentication() const {
  co_return AuthenticationGrant::GRANTED;
}

}  // namespace arangodb
