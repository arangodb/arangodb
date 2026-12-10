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

#include "RestDatabaseHandler.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Basics/Result.h"
#include "Cluster/ClusterFeature.h"
#include "Cluster/ClusterInfo.h"
#include "Cluster/ServerState.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "StorageEngine/StorageEngine.h"
#include "Utils/Events.h"
#include "VocBase/Methods/Databases.h"
#include "VocBase/vocbase.h"

#include <velocypack/Builder.h>
#include <velocypack/Iterator.h>

using namespace arangodb;
using namespace arangodb::basics;
using namespace arangodb::rest;

RestDatabaseHandler::RestDatabaseHandler(
    application_features::ApplicationServer& server, GeneralRequest* request,
    GeneralResponse* response)
    : RestVocbaseBaseHandler(server, request, response) {}

// Mounted at /_api/database (prefix)
RestStatus RestDatabaseHandler::execute() {
  // extract the request type
  rest::RequestType const type = _request->requestType();
  if (type == rest::RequestType::GET) {
    return getDatabases();
  } else if (type == rest::RequestType::POST) {
    return createDatabase();
  } else if (type == rest::RequestType::DELETE_REQ) {
    return deleteDatabase();
  } else {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);

    return RestStatus::DONE;
  }
}

async<Result> RestDatabaseHandler::checkDatabaseAccess() const {
  constexpr std::string_view pathApiDatabaseUser("/_api/database/user");

  auto const& path = _request->requestPath();

  if (_request->authenticated() && path == pathApiDatabaseUser) {
    // This is the route the UI uses to list the databases a user has access to,
    // directly after login to bring up a dialog to let the user choose a
    // database. Therefore, we must allow this, even if the user has no access
    // to the _system database.
    co_return Result{};
  }

  co_return co_await RestBaseHandler::checkDatabaseAccess();
}

// //////////////////////////////////////////////////////////////////////////////
// / @brief get database infos
// //////////////////////////////////////////////////////////////////////////////
RestStatus RestDatabaseHandler::getDatabases() {
  std::vector<std::string> const& suffixes = _request->suffixes();
  if (suffixes.size() > 1) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER);
    return RestStatus::DONE;
  }

  LOG_SECURITY_IF(
      "0b8d4", DEBUG, Logger::REQUESTS, LogSecurity::DataAccess,
      ServerState::instance()->isSingleServerOrCoordinator() &&
          !suffixes.empty() &&
          (suffixes[0] == "current" || suffixes[0] == "shardStatistics"))
      << "ddl-read: read database " << suffixes[0] << " requested, database '"
      << _vocbase.name() << "', user '" << _context.user() << "'";

  Result res;
  VPackBuilder builder;
  if (suffixes.empty() || suffixes[0] == "user") {
    std::vector<std::string> names;
    if (suffixes.empty()) {
      if (!_vocbase.isSystem()) {
        res.reset(TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE);
      } else {
        names =
            methods::Databases::list(server(), /* onlyCurrentUser = */ false);
      }
    } else if (suffixes[0] == "user") {
      // When we get here, we usually are either authenticated or authentication
      // is disabled, so no need to check further.
      // Earlier versions than 3.12.10 however, did an additional check for
      // the case that --server.authentication-unix-sockets=false
      // and some request comes in via the unix domain socket. We have decided
      // to get rid of this check here, since the code without "user" suffix
      // has never been separately checked.
      names = methods::Databases::list(server(), /* onlyCurrentUser = */ true);
    }

    // return database names in sorted order
    std::sort(names.begin(), names.end());

    builder.openArray();
    for (auto const& name : names) {
      builder.add(VPackValue(name));
    }
    builder.close();
  } else if (suffixes[0] == "current") {
    _vocbase.toVelocyPack(builder);
  } else if (suffixes[0] == "shardStatistics") {
    // shard statistics for the database
    if (!ServerState::instance()->isCoordinator()) {
      res.reset(TRI_ERROR_CLUSTER_ONLY_ON_COORDINATOR);
    } else {
      std::string const& restrictServer = _request->value("DBserver");
      ClusterInfo& ci = server().getFeature<ClusterFeature>().clusterInfo();
      res = ci.getShardStatisticsForDatabase(_vocbase.name(), restrictServer,
                                             builder);
    }
  }

  if (res.fail()) {
    generateError(res);
  } else if (builder.isEmpty()) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_BAD_PARAMETER);
  } else {
    generateOk(rest::ResponseCode::OK, builder.slice());
  }
  return RestStatus::DONE;
}

RestStatus RestDatabaseHandler::createDatabase() {
  if (!_vocbase.isSystem()) {
    generateError(
        GeneralResponse::responseCode(TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE),
        TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE);
    events::CreateDatabase("", Result(TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE),
                           _context);
    return RestStatus::DONE;
  }

  std::vector<std::string> const& suffixes = _request->suffixes();
  bool parseSuccess = false;
  VPackSlice body = this->parseVPackBody(parseSuccess);
  if (!suffixes.empty() || !parseSuccess) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER);
    events::CreateDatabase("", Result(TRI_ERROR_BAD_PARAMETER), _context);
    return RestStatus::DONE;
  }

  std::string dbName;
  VPackSlice nameVal = body.get("name");
  if (nameVal.isString()) {
    dbName = nameVal.copyString();
  }
  VPackSlice options = body.get("options");
  VPackSlice users = body.get("users");

  LOG_SECURITY_IF("e5f19", DEBUG, Logger::REQUESTS,
                  LogSecurity::ConfigurationChanges,
                  ServerState::instance()->isSingleServerOrCoordinator())
      << "ddl: create database requested, database '" << dbName << "', user '"
      << _context.user() << "'";

  auto& engine = server().getFeature<StorageEngine>();
  Result res = methods::Databases::create(server(), engine, _context, dbName,
                                          users, options);
  if (res.ok()) {
    generateOk(rest::ResponseCode::CREATED, VPackSlice::trueSlice());
  } else {
    if (res.is(TRI_ERROR_FORBIDDEN) ||
        res.is(TRI_ERROR_ARANGO_DUPLICATE_NAME)) {
      generateError(res);
    } else {  // http_server compatibility
      generateError(rest::ResponseCode::BAD, res.errorNumber(),
                    res.errorMessage());
    }
  }
  return RestStatus::DONE;
}

RestStatus RestDatabaseHandler::deleteDatabase() {
  if (!_vocbase.isSystem()) {
    generateError(
        GeneralResponse::responseCode(TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE),
        TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE);
    events::DropDatabase("", Result(TRI_ERROR_ARANGO_USE_SYSTEM_DATABASE),
                         _context);
    return RestStatus::DONE;
  }
  std::vector<std::string> const& suffixes = _request->decodedSuffixes();
  if (suffixes.size() != 1) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER);
    events::DropDatabase("", Result(TRI_ERROR_HTTP_BAD_PARAMETER), _context);
    return RestStatus::DONE;
  }

  std::string const& dbName = suffixes[0];
  LOG_SECURITY_IF("6a3c0", DEBUG, Logger::REQUESTS,
                  LogSecurity::ConfigurationChanges,
                  ServerState::instance()->isSingleServerOrCoordinator())
      << "ddl: drop database requested, database '" << dbName << "', user '"
      << _context.user() << "'";

  Result res = methods::Databases::drop(_context, &_vocbase, dbName);

  if (res.ok()) {
    generateOk(rest::ResponseCode::OK, VPackSlice::trueSlice());
  } else {
    generateError(res);
  }

  return RestStatus::DONE;
}
