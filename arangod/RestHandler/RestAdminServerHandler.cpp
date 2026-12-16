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

#include "RestAdminServerHandler.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Auth/Handler.h"
#include "Auth/UserManager.h"
#include "Cluster/ClusterFeature.h"
#include "GeneralServer/GeneralServerFeature.h"
#include "GeneralServer/SslServerFeature.h"
#include "Inspection/VPack.h"
#include "Logger/LogMacros.h"
#include "RestServer/ApiRecordingFeature.h"
#include "Scheduler/Scheduler.h"
#include "Scheduler/SchedulerFeature.h"
#include "StorageEngine/StorageEngine.h"
#include "Utils/ExecContext.h"
#include "VocBase/VocbaseInfo.h"

using namespace arangodb;
using namespace arangodb::basics;
using namespace arangodb::rest;

namespace {
std::string_view modeName(bool readOnly) {
  return readOnly ? "readonly" : "default";
}

void addTLSFingerprints(VPackSlice tlsData, VPackBuilder& out) {
  for (auto it : VPackObjectIterator(tlsData)) {
    if (auto sha256 = it.value.get("sha256"); sha256.isString()) {
      out.add(it.key.stringView(), sha256);
    } else {
      // the "SNI" sub-object, or an entry without a configured file
      VPackObjectBuilder nested(&out, it.key.stringView());
      addTLSFingerprints(it.value, out);
    }
  }
}

// The certificates in the TLS data are too large for a log line, so the
// files they come from are represented by their SHA256 instead.
VPackBuilder tlsFingerprints(VPackSlice tlsData) {
  VPackBuilder result;
  {
    VPackObjectBuilder guard(&result);
    addTLSFingerprints(tlsData, result);
  }
  return result;
}
}  // namespace

RestAdminServerHandler::RestAdminServerHandler(
    application_features::ApplicationServer& server, GeneralRequest* request,
    GeneralResponse* response)
    : RestBaseHandler(server, request, response),
      _engine(server.getFeature<StorageEngine>()),
      _apiRecordingFeature(server.getFeature<ApiRecordingFeature>()) {}

// Mounted at /_admin/server (prefix)
RestStatus RestAdminServerHandler::execute() {
  std::vector<std::string> const& suffixes = _request->suffixes();
  if (suffixes.size() == 1 && suffixes[0] == "mode") {
    handleMode();
  } else if (suffixes.size() == 1 && suffixes[0] == "id") {
    handleId();
  } else if (suffixes.size() == 1 && suffixes[0] == "role") {
    handleRole();
  } else if (suffixes.size() == 1 && suffixes[0] == "availability") {
    handleAvailability();
  } else if (suffixes.size() == 1 && suffixes[0] == "databaseDefaults") {
    handleDatabaseDefaults();
  } else if (suffixes.size() == 1 && suffixes[0] == "tls") {
    handleTLS();
  } else if (suffixes.size() == 1 && suffixes[0] == "jwt") {
    handleJWTSecretsReload();
  } else if (suffixes.size() == 1 && suffixes[0] == "encryption") {
    handleEncryptionKeyRotation();
  } else if (suffixes.size() == 1 && suffixes[0] == "api-calls") {
    handleApiCalls();
  } else if (suffixes.size() == 1 && suffixes[0] == "aql-queries") {
    handleAqlRecordedQueries();
  } else if (suffixes.size() == 1 && suffixes[0] == "wal-files") {
    handleGetWalFileList();
  } else {
    generateError(rest::ResponseCode::NOT_FOUND, TRI_ERROR_HTTP_NOT_FOUND);
  }
  return RestStatus::DONE;
}

async<RestHandler::AuthenticationGrant>
RestAdminServerHandler::checkUserAuthentication() const {
  auto const& suffixes = _request->suffixes();
  if (suffixes.size() == 1 && suffixes[0] == "availability") {
    co_return AuthenticationGrant::GRANTED_EARLY;
  }

  co_return co_await RestBaseHandler::checkUserAuthentication();
}

void RestAdminServerHandler::writeModeResult(bool readOnly) {
  VPackBuilder builder;
  {
    VPackObjectBuilder b(&builder);
    builder.add("mode", VPackValue(modeName(readOnly)));
  }
  generateOk(rest::ResponseCode::OK, builder);
}

void RestAdminServerHandler::handleId() {
  if (_request->requestType() != rest::RequestType::GET) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return;
  }

  auto instance = ServerState::instance();
  if (!instance->isRunningInCluster()) {
    // old behavior...klingt komisch, is aber so
    generateError(rest::ResponseCode::SERVER_ERROR,
                  TRI_ERROR_HTTP_SERVER_ERROR);
    return;
  }

  VPackBuilder builder;
  {
    VPackObjectBuilder b(&builder);
    builder.add("id", VPackValue(instance->getId()));
  }
  generateOk(rest::ResponseCode::OK, builder);
}

void RestAdminServerHandler::handleRole() {
  if (_request->requestType() != rest::RequestType::GET) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return;
  }
  auto state = ServerState::instance();
  VPackBuilder builder;
  {
    VPackObjectBuilder b(&builder);
    builder.add("role", VPackValue(state->roleToString(state->getRole())));
    builder.add("mode", VPackValue("default"));
  }
  generateOk(rest::ResponseCode::OK, builder);
}

/// @brief simple availability check
/// this handler does not require authentication
/// it will return HTTP 200 in case the server is up and usable,
/// and not in read-only mode .
/// will return HTTP 503 in case the server is starting, stopping,
/// or set to read-only.
void RestAdminServerHandler::handleAvailability() {
  if (_request->requestType() != rest::RequestType::GET) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return;
  }

  ExecContextSuperuserScope scope;

  bool available = false;
  switch (ServerState::mode()) {
    case ServerState::Mode::DEFAULT: {
      available = !server().isStopping();
      Scheduler* scheduler = SchedulerFeature::SCHEDULER;
      if (available && scheduler) {
        // if the scheduler's queue is more than x% full, render
        // the server unavailable
        double unavailabilityFillGrade =
            scheduler->unavailabilityQueueFillGrade();
        if (unavailabilityFillGrade > 0.0) {
          double fillGrade = scheduler->approximateQueueFillGrade();
          if (fillGrade >= unavailabilityFillGrade) {
            // oops, queue is relatively full
            available = false;
          }
        }
      }
      if (available) {
        // also ask storage engine for its health
        available = _engine.healthCheck().res.ok();
      }
      break;
    }
    case ServerState::Mode::STARTUP:
    case ServerState::Mode::MAINTENANCE:
    case ServerState::Mode::INVALID:
      TRI_ASSERT(!available);
      break;
  }

  if (!available) {
    // this will produce an HTTP 503 result
    generateError(rest::ResponseCode::SERVICE_UNAVAILABLE,
                  TRI_ERROR_HTTP_SERVICE_UNAVAILABLE);
  } else {
    // this will produce an HTTP 200 result
    writeModeResult(ServerState::readOnly());
  }
}

void RestAdminServerHandler::handleMode() {
  auto const requestType = _request->requestType();
  if (requestType == rest::RequestType::GET) {
    writeModeResult(ServerState::readOnly());
  } else if (requestType == rest::RequestType::PUT) {
    if (auto r = ExecContext::current().canUseAdminAction(
            auth::perms::AdminReadOnlyMode{});
        r.fail()) {
      generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_FORBIDDEN,
                    r.errorMessage());
      return;
    }

    bool parseSuccess = false;
    VPackSlice slice = this->parseVPackBody(parseSuccess);
    if (!parseSuccess) {
      generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                    "invalid JSON");
      return;
    }

    if (!slice.isObject()) {
      generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                    "body must be an object");
      return;
    }

    auto modeSlice = slice.get("mode");
    if (!modeSlice.isString()) {
      generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                    "mode must be a string");
      return;
    }

    // readOnly() also reflects a license-imposed read-only state, which this
    // API does not change
    bool const wasReadOnly = ServerState::readOnlyByAPI();
    Result res;
    if (modeSlice.compareString("readonly") == 0) {
      res = ServerState::instance()->propagateClusterReadOnly(true);
    } else if (modeSlice.compareString("default") == 0) {
      res = ServerState::instance()->propagateClusterReadOnly(false);
    } else {
      generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                    "mode invalid");
      return;
    }

    if (res.fail()) {
      generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_SERVER_ERROR,
                    "couldn't set requested mode");
      LOG_TOPIC("02050", ERR, Logger::FIXME)
          << "Couldn't set requested mode: " << res.errorMessage();
      return;
    }
    LOG_SECURITY("d2222", INFO, Logger::CONFIG,
                 LogSecurity::ConfigurationChanges)
        << "server mode changed from '" << modeName(wasReadOnly) << "' to '"
        << modeName(ServerState::readOnlyByAPI()) << "'";
    writeModeResult(ServerState::readOnly());
  } else {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
  }
}

void RestAdminServerHandler::handleDatabaseDefaults() {
  auto defaults = getVocbaseOptions(server(), VPackSlice::emptyObjectSlice(),
                                    /*strictValidation*/ false);
  if (server().getFeature<ClusterFeature>().forceOneShard()) {
    defaults.sharding = "single";
  }
  VPackBuilder builder;

  builder.openObject();
  addClusterOptions(builder, defaults);
  builder.close();
  generateResult(rest::ResponseCode::OK, builder.slice());
}

void RestAdminServerHandler::handleTLS() {
  auto const requestType = _request->requestType();
  VPackBuilder builder;
  auto& sslServerFeature = server().getFeature<SslServerFeature>();
  // only reachable while the HTTP server is running
  TRI_ASSERT(sslServerFeature.isEnabled());
  if (requestType == rest::RequestType::GET) {
    // Put together a TLS-based cocktail:
    sslServerFeature.dumpTLSData(builder);
    generateOk(rest::ResponseCode::OK, builder.slice());
  } else if (requestType == rest::RequestType::POST) {
    // Only the superuser may reload TLS data:
    if (!ExecContext::current().isSuperuserOrDisabledForPrivilegedOperation()) {
      generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_FORBIDDEN,
                    "only superusers may reload TLS data");
      return;
    }

    VPackBuilder oldTLSData;
    sslServerFeature.dumpTLSData(oldTLSData);
    auto& gs = server().getFeature<GeneralServerFeature>();
    Result res = gs.reloadTLS();
    if (res.fail()) {
      generateError(rest::ResponseCode::BAD, res.errorNumber(),
                    res.errorMessage());
      return;
    }
    sslServerFeature.dumpTLSData(builder);
    LOG_SECURITY("d984b", INFO, Logger::CONFIG,
                 LogSecurity::ConfigurationChanges)
        << "TLS keyfile, CA and SNI data reloaded, old SHA256 hashes: "
        << tlsFingerprints(oldTLSData.slice()).slice().toJson()
        << ", new SHA256 hashes: "
        << tlsFingerprints(builder.slice()).slice().toJson();
    generateOk(rest::ResponseCode::OK, builder.slice());
  } else {
    generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_FORBIDDEN);
  }
}

#ifndef USE_ENTERPRISE
void RestAdminServerHandler::handleJWTSecretsReload() {
  generateError(rest::ResponseCode::NOT_FOUND, TRI_ERROR_HTTP_NOT_FOUND);
}

void RestAdminServerHandler::handleEncryptionKeyRotation() {
  generateError(rest::ResponseCode::NOT_FOUND, TRI_ERROR_HTTP_NOT_FOUND);
}
#endif

void RestAdminServerHandler::handleApiCalls() {
  if (_request->requestType() != rest::RequestType::GET) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return;
  }

  // Check if recording API is enabled
  if (!_apiRecordingFeature.isAPIEnabled()) {
    generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_HTTP_FORBIDDEN,
                  "The recording API has been disabled");
    return;
  }

  // Check permission level
  if (_apiRecordingFeature.onlySuperUser()) {
    if (!ExecContext::current().isSuperuserOrDisabledForPrivilegedOperation()) {
      generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_HTTP_FORBIDDEN,
                    "You need super user rights for recording API operations");
      return;
    }
  } else {
    if (auto r = ExecContext::current().canUseAdminAction(
            auth::perms::AdminApiCalls{});
        r.fail()) {
      generateError(r);
      return;
    }
  }

  VPackBuilder builder;
  {
    VPackObjectBuilder guard(&builder);
    builder.add(VPackValue("calls"));
    {
      VPackArrayBuilder guard2(&builder);

      // Use doForApiCallRecords to iterate through records
      _apiRecordingFeature.doForApiCallRecords(
          [&builder](ApiCallRecord const& record) {
            arangodb::velocypack::serialize(builder, record);
          });
    }
  }
  generateOk(rest::ResponseCode::OK, builder.slice());
}

void RestAdminServerHandler::handleAqlRecordedQueries() {
  if (_request->requestType() != rest::RequestType::GET) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return;
  }
  if (!ServerState::instance()->isCoordinator() &&
      !ServerState::instance()->isSingleServer()) {
    generateError(
        Result(TRI_ERROR_NOT_IMPLEMENTED,
               "API only available on Coordinators and single servers"));
    return;
  }

  // Check if recording API is enabled
  if (!_apiRecordingFeature.isAPIEnabled()) {
    generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_HTTP_FORBIDDEN,
                  "recording API is disabled");
    return;
  }

  // Check permission level
  if (_apiRecordingFeature.onlySuperUser()) {
    if (!ExecContext::current().isSuperuserOrDisabledForPrivilegedOperation()) {
      generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_HTTP_FORBIDDEN,
                    "you need super user rights for recording API operations");
      return;
    }
  } else {
    if (auto r = ExecContext::current().canUseAdminAction(
            auth::perms::AdminAqlQueries{});
        r.fail()) {
      generateError(r);
      return;
    }
  }

  VPackBuilder builder;
  {
    VPackObjectBuilder guard(&builder);
    builder.add(VPackValue("queries"));
    {
      VPackArrayBuilder guard2(&builder);

      // Use doForAqlQueryRecords to iterate through records
      _apiRecordingFeature.doForAqlQueryRecords(
          [&builder](AqlQueryRecord const& record) {
            arangodb::velocypack::serialize(builder, record);
          });
    }
  }
  generateOk(rest::ResponseCode::OK, builder.slice());
}

void RestAdminServerHandler::handleGetWalFileList() {
  if (_request->requestType() != rest::RequestType::GET) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    return;
  }
  if (!ServerState::instance()->isSingleServer()) {
    generateError(Result(TRI_ERROR_NOT_IMPLEMENTED,
                         "API only available on single servers"));
    return;
  }

  std::vector<std::string> names = _engine.currentWalFiles();
  std::sort(names.begin(), names.end());
  VPackBuilder builder;
  {
    VPackArrayBuilder guard2(&builder);
    for (auto walFileName : names) {
      builder.add(VPackValue(walFileName));
    }
  }
  generateOk(rest::ResponseCode::OK, builder.slice());
}
