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

#include "RestTtlHandler.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Cluster/ClusterInfo.h"
#include "Cluster/ServerState.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "RestServer/TtlFeature.h"
#include "VocBase/Methods/Ttl.h"
#include "VocBase/vocbase.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Builder.h>

#include <optional>
#include <string>

using namespace arangodb;
using namespace arangodb::basics;
using namespace arangodb::rest;

RestTtlHandler::RestTtlHandler(application_features::ApplicationServer& server,
                               GeneralRequest* request,
                               GeneralResponse* response)
    : RestVocbaseBaseHandler(server, request, response) {}

// Mounted at /_api/ttl (prefix)
RestStatus RestTtlHandler::execute() {
  if (!_vocbase.isSystem()) {
    // ttl operations only allowed in _system database
    generateError(Result(TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE));
    return RestStatus::DONE;
  }

  std::vector<std::string> const& suffixes = _request->suffixes();
  if (suffixes.size() == 1) {
    if (suffixes[0] == "properties") {
      return handleProperties();
    } else if (suffixes[0] == "statistics") {
      return handleStatistics();
    }
  }

  generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER);
  return RestStatus::DONE;
}

RestStatus RestTtlHandler::handleProperties() {
  // extract the request type
  rest::RequestType const type = _request->requestType();
  if (type == rest::RequestType::GET) {
    VPackBuilder builder;
    Result result = methods::Ttl::getProperties(
        _vocbase.server().getFeature<TtlFeature>(), builder);

    if (result.fail()) {
      generateError(result);
    } else {
      generateOk(rest::ResponseCode::OK, builder.slice());
    }

    return RestStatus::DONE;
  } else if (type == rest::RequestType::PUT) {
    bool parseSuccess = false;
    VPackSlice body = this->parseVPackBody(parseSuccess);

    if (!parseSuccess) {
      // error message generated in parseVPackBody
      return RestStatus::DONE;
    }

    auto& ttlFeature = _vocbase.server().getFeature<TtlFeature>();
    // A coordinator only forwards the change to all DB-Servers, each of which
    // logs its own old value. Reading it here would cost another round trip
    // to all of them.
    std::optional<VPackBuilder> oldProperties;
    if (!ServerState::instance()->isCoordinator()) {
      oldProperties.emplace();
      if (methods::Ttl::getProperties(ttlFeature, *oldProperties).fail()) {
        // not knowing the previous value must not prevent the change
        oldProperties.reset();
      }
    }

    VPackBuilder builder;
    Result result = methods::Ttl::setProperties(ttlFeature, body, builder);

    if (result.fail()) {
      generateError(result);
    } else {
      LOG_SECURITY("a301d", INFO, Logger::CONFIG,
                   LogSecurity::ConfigurationChanges)
          << "TTL index background thread properties changed, "
          << (oldProperties.has_value()
                  ? absl::StrCat("old properties: ",
                                 oldProperties->slice().toJson(), ", ")
                  : std::string{})
          << "new properties: " << builder.slice().toJson();
      generateOk(rest::ResponseCode::OK, builder.slice());
    }

    return RestStatus::DONE;
  }

  generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
  return RestStatus::DONE;
}

RestStatus RestTtlHandler::handleStatistics() {
  // extract the request type - only GET is allowed here
  rest::RequestType const type = _request->requestType();
  if (type == rest::RequestType::GET) {
    VPackBuilder builder;
    Result result = methods::Ttl::getStatistics(
        _vocbase.server().getFeature<TtlFeature>(), builder);

    if (result.fail()) {
      generateError(result);
    } else {
      generateOk(rest::ResponseCode::OK, builder.slice());
    }

    return RestStatus::DONE;
  }

  generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
  return RestStatus::DONE;
}
