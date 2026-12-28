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

#include "RestQueryHandler.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Aql/OptimizerRulesFeature.h"
#include "Aql/Query.h"
#include "Aql/QueryList.h"
#include "Aql/QueryRegistry.h"
#include "Auth/TokenCache.h"
#include "Basics/StringUtils.h"
#include "Basics/VelocyPackHelper.h"
#include "Cluster/ClusterFeature.h"
#include "Cluster/ClusterInfo.h"
#include "Cluster/ClusterMethods.h"
#include "Cluster/ServerState.h"
#include "GeneralServer/AuthenticationFeature.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Network/Methods.h"
#include "Network/NetworkFeature.h"
#include "Network/Utils.h"
#include "RestServer/QueryRegistryFeature.h"
#include "Transaction/Helpers.h"
#include "Transaction/OperationOrigin.h"
#include "Transaction/StandaloneContext.h"
#include "Utils/ExecContext.h"
#include "VocBase/Methods/Queries.h"
#include "VocBase/vocbase.h"
#include "Ssl/jwt.h"

#include <velocypack/Iterator.h>

using namespace arangodb;
using namespace arangodb::aql;
using namespace arangodb::basics;
using namespace arangodb::rest;

namespace {
// adds the properties to an open object
void addQueryTrackingProperties(QueryList const& queryList,
                                VPackBuilder& result) {
  result.add("enabled", VPackValue(queryList.enabled()));
  result.add("trackSlowQueries", VPackValue(queryList.trackSlowQueries()));
  result.add("trackBindVars", VPackValue(queryList.trackBindVars()));
  result.add("maxSlowQueries", VPackValue(queryList.maxSlowQueries()));
  result.add("slowQueryThreshold", VPackValue(queryList.slowQueryThreshold()));
  result.add("misestimateFactor", VPackValue(queryList.misestimateFactor()));
  result.add("logMisestimates", VPackValue(queryList.logMisestimates()));
  result.add("slowStreamingQueryThreshold",
             VPackValue(queryList.slowStreamingQueryThreshold()));
  result.add("maxQueryStringLength",
             VPackValue(queryList.maxQueryStringLength()));
}

VPackBuilder queryTrackingProperties(QueryList const& queryList) {
  VPackBuilder result;
  {
    VPackObjectBuilder guard(&result);
    addQueryTrackingProperties(queryList, result);
  }
  return result;
}
}  // namespace

RestQueryHandler::RestQueryHandler(
    application_features::ApplicationServer& server, GeneralRequest* request,
    GeneralResponse* response)
    : RestVocbaseBaseHandler(server, request, response) {}

// Mounted at /_api/query (prefix)
RestStatus RestQueryHandler::execute() {
  // extract the sub-request type
  auto const type = _request->requestType();

  // execute one of the CRUD methods
  switch (type) {
    case rest::RequestType::DELETE_REQ:
      deleteQuery();
      break;
    case rest::RequestType::GET: {
      auto const& suffixes = _request->suffixes();
      if (suffixes.size() == 1 && suffixes[0] == "rules") {
        handleAvailableOptimizerRules();
      } else if (suffixes.size() == 1 && suffixes[0] == "registry") {
        dumpQueryRegistry();
      } else {
        readQuery();
      }
    } break;
    case rest::RequestType::PUT:
      replaceProperties();
      break;
    case rest::RequestType::POST:
      parseQuery();
      break;
    default:
      generateNotImplemented("ILLEGAL /_api/query");
      break;
  }

  // this handler is done
  return RestStatus::DONE;
}

void RestQueryHandler::dumpQueryRegistry() {
  if (!ExecContext::current().isSuperuserOrDisabledForPrivilegedOperation()) {
    generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_FORBIDDEN);
    return;
  }

  bool const fanout = ServerState::instance()->isCoordinator() &&
                      !_request->parsedValue("local", false);

  VPackBuilder builder;
  builder.openObject();
  builder.add("queries", VPackValue(VPackValueType::Array));

  if (fanout) {
    TRI_ASSERT(ServerState::instance()->isCoordinator());
    auto& ci = _vocbase.server().getFeature<ClusterFeature>().clusterInfo();

    NetworkFeature const& nf = _vocbase.server().getFeature<NetworkFeature>();
    network::ConnectionPool* pool = nf.pool();
    if (pool == nullptr) {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_SHUTTING_DOWN);
    }

    std::vector<network::FutureRes> futures;
    auto auth = AuthenticationFeature::instance();

    network::RequestOptions options;
    options.database = _vocbase.name();
    options.timeout = network::Timeout(30.0);
    options.param("local", "true");

    VPackBuffer<uint8_t> body;

    auto servers = ci.getCurrentDBServers();

    for (auto const& server : servers) {
      if (server == ServerState::instance()->getId()) {
        // ourselves!
        continue;
      }

      network::Headers headers;
      if (auth != nullptr && auth->isActive()) {
        auto const& username = ExecContext::current().user();

        if (!username.empty()) {
          headers.try_emplace(
              StaticStrings::Authorization,
              "bearer " + auth::generateUserToken(
                              auth->tokenCache().jwtSecret(), username));
        } else {
          headers.try_emplace(StaticStrings::Authorization,
                              "bearer " + auth->tokenCache().jwtToken());
        }
      }

      auto f = network::sendRequestRetry(
          pool, "server:" + server, fuerte::RestVerb::Get,
          "/_api/query/registry", body, options, std::move(headers));
      futures.emplace_back(std::move(f));
    }

    if (!futures.empty()) {
      auto responses = futures::collectAll(futures).waitAndGet();
      for (auto const& it : responses) {
        if (!it.hasValue()) {
          THROW_ARANGO_EXCEPTION(TRI_ERROR_CLUSTER_BACKEND_UNAVAILABLE);
        }
        auto& res = it.get();
        if (res.statusCode() == fuerte::StatusOK) {
          VPackSlice slice = res.slice();
          if (slice.isObject()) {
            slice = slice.get("queries");
            if (slice.isArray()) {
              builder.add(VPackArrayIterator(slice));
            }
          }
        }
      }
    }
  } else {
    auto* queryRegistry = QueryRegistryFeature::registry();
    if (queryRegistry != nullptr) {
      queryRegistry->toVelocyPack(builder);
    }
  }

  builder.close();  // "queries" array
  builder.close();  // object

  generateResult(rest::ResponseCode::OK, builder.slice());
}

void RestQueryHandler::handleAvailableOptimizerRules() {
  VPackBuilder builder;
  builder.openArray();
  auto const& optimizerRules = OptimizerRulesFeature::rules();
  for (auto const& optimizerRule : optimizerRules) {
    builder.openObject();
    builder.add("name", VPackValue(optimizerRule.name));
    builder.add("description", VPackValue(optimizerRule.description));
    builder.add(velocypack::Value("flags"));
    builder.openObject();
    builder.add("hidden", VPackValue(optimizerRule.isHidden()));
    builder.add("clusterOnly", VPackValue(optimizerRule.isClusterOnly()));
    builder.add("canBeDisabled", VPackValue(optimizerRule.canBeDisabled()));
    builder.add("canCreateAdditionalPlans",
                VPackValue(optimizerRule.canCreateAdditionalPlans()));
    builder.add("disabledByDefault",
                VPackValue(optimizerRule.isDisabledByDefault()));
    builder.add("enterpriseOnly", VPackValue(optimizerRule.isEnterpriseOnly()));
    builder.close();
    builder.close();
  }
  builder.close();

  generateResult(rest::ResponseCode::OK, builder.slice());
}

void RestQueryHandler::readQueryProperties() {
  auto queryList = _vocbase.queryList();
  VPackBuilder result;

  result.add(VPackValue(VPackValueType::Object));
  result.add(StaticStrings::Error, VPackValue(false));
  result.add(StaticStrings::Code, VPackValue((int)rest::ResponseCode::OK));
  addQueryTrackingProperties(*queryList, result);
  result.close();

  generateResult(rest::ResponseCode::OK, result.slice());
}

void RestQueryHandler::readQuery(bool slow) {
  Result res;
  VPackBuilder result;

  bool const allDatabases = _request->parsedValue("all", false);
  bool const fanout = ServerState::instance()->isCoordinator() &&
                      !_request->parsedValue("local", false);
  if (slow) {
    res = methods::Queries::listSlow(_vocbase, result, allDatabases, fanout);
  } else {
    res = methods::Queries::listCurrent(_vocbase, result, allDatabases, fanout);
  }

  if (res.ok()) {
    generateResult(rest::ResponseCode::OK, result.slice());
  } else {
    generateError(res);
  }
}

/// @brief returns AQL query tracking
void RestQueryHandler::readQuery() {
  auto const& suffixes = _request->suffixes();

  if (suffixes.size() != 1) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                  "expecting GET /_api/query/<type>");
    return;
  }

  auto const& name = suffixes[0];

  if (name == "slow") {
    readQuery(true);
  } else if (name == "current") {
    readQuery(false);
  } else if (name == "properties") {
    readQueryProperties();
  } else {
    generateError(rest::ResponseCode::NOT_FOUND, TRI_ERROR_HTTP_NOT_FOUND,
                  "unknown type '" + name +
                      "', expecting 'slow', 'current', or 'properties'");
  }
}

void RestQueryHandler::deleteQuerySlow() {
  bool const allDatabases = _request->parsedValue("all", false);
  bool const fanout = ServerState::instance()->isCoordinator() &&
                      !_request->parsedValue("local", false);

  Result res = methods::Queries::clearSlow(_vocbase, allDatabases, fanout);

  if (res.ok()) {
    generateOk(rest::ResponseCode::OK, velocypack::Slice::noneSlice());
  } else {
    generateError(res);
  }
}

void RestQueryHandler::killQuery(std::string const& id) {
  bool const allDatabases = _request->parsedValue("all", false);
  Result res =
      methods::Queries::kill(_vocbase, StringUtils::uint64(id), allDatabases);

  if (res.ok()) {
    generateOk(rest::ResponseCode::OK, velocypack::Slice::noneSlice());
  } else {
    generateError(res);
  }
}

/// @brief interrupts a query
void RestQueryHandler::deleteQuery() {
  auto const& suffixes = _request->suffixes();

  if (suffixes.size() != 1) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                  "expecting DELETE /_api/query/<id> or /_api/query/slow");
    return;
  }

  auto const& id = suffixes[0];

  if (id == "slow") {
    deleteQuerySlow();
  } else {
    killQuery(id);
  }
}

void RestQueryHandler::replaceProperties() {
  auto const& suffixes = _request->suffixes();

  if (suffixes.size() != 1 || suffixes[0] != "properties") {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                  "expecting PUT /_api/query/properties");
    return;
  }

  if (auto r = ExecContext::current().canUpdateQueryProperties(_vocbase.name());
      r.fail()) {
    generateError(r);
    return;
  }

  bool parseSuccess = false;
  VPackSlice body = this->parseVPackBody(parseSuccess);
  if (!parseSuccess) {
    // error message generated in parseVPackBody
    return;
  }

  if (!body.isObject()) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                  "expecting a JSON object as body");
    return;
  }

  auto queryList = _vocbase.queryList();
  VPackBuilder const oldProperties = queryTrackingProperties(*queryList);
  bool enabled = queryList->enabled();
  bool trackSlowQueries = queryList->trackSlowQueries();
  bool trackBindVars = queryList->trackBindVars();
  size_t maxSlowQueries = queryList->maxSlowQueries();
  double slowQueryThreshold = queryList->slowQueryThreshold();
  double misestimateFactor = queryList->misestimateFactor();
  bool logMisestimates = queryList->logMisestimates();
  double slowStreamingQueryThreshold = queryList->slowStreamingQueryThreshold();
  size_t maxQueryStringLength = queryList->maxQueryStringLength();

  VPackSlice attribute;
  attribute = body.get("enabled");
  if (attribute.isBool()) {
    enabled = attribute.getBool();
  }

  attribute = body.get("trackSlowQueries");
  if (attribute.isBool()) {
    trackSlowQueries = attribute.getBool();
  }

  attribute = body.get("trackBindVars");
  if (attribute.isBool()) {
    trackBindVars = attribute.getBool();
  }

  attribute = body.get("maxSlowQueries");
  if (attribute.isInteger()) {
    maxSlowQueries = static_cast<size_t>(attribute.getUInt());
  }

  attribute = body.get("slowQueryThreshold");
  if (attribute.isNumber()) {
    slowQueryThreshold = attribute.getNumber<double>();
  }

  attribute = body.get("misestimateFactor");
  if (attribute.isNumber()) {
    misestimateFactor = attribute.getNumber<double>();
    // a factor of 1 or less flags every query
    if (misestimateFactor != 0.0 && !(misestimateFactor > 1.0)) {
      generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                    "misestimateFactor must be 0 or greater than 1");
      return;
    }
  }

  attribute = body.get("logMisestimates");
  if (attribute.isBoolean()) {
    logMisestimates = attribute.getBoolean();
  }

  attribute = body.get("slowStreamingQueryThreshold");
  if (attribute.isNumber()) {
    slowStreamingQueryThreshold = attribute.getNumber<double>();
  }

  attribute = body.get("maxQueryStringLength");
  if (attribute.isInteger()) {
    maxQueryStringLength = static_cast<size_t>(attribute.getUInt());
  }

  queryList->enabled(enabled);
  queryList->trackSlowQueries(trackSlowQueries);
  queryList->trackBindVars(trackBindVars);
  queryList->maxSlowQueries(maxSlowQueries);
  queryList->slowQueryThreshold(slowQueryThreshold);
  queryList->misestimateFactor(misestimateFactor);
  queryList->logMisestimates(logMisestimates);
  queryList->slowStreamingQueryThreshold(slowStreamingQueryThreshold);
  queryList->maxQueryStringLength(maxQueryStringLength);

  LOG_SECURITY("b20a7", INFO, Logger::CONFIG, LogSecurity::ConfigurationChanges)
      << "query tracking properties of database '" << _vocbase.name()
      << "' changed, old properties: " << oldProperties.slice().toJson()
      << ", new properties: "
      << queryTrackingProperties(*queryList).slice().toJson();

  readQueryProperties();
}

void RestQueryHandler::parseQuery() {
  auto const& suffixes = _request->suffixes();

  if (!suffixes.empty()) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                  "expecting POST /_api/query");
    return;
  }

  bool parseSuccess = false;
  VPackSlice body = this->parseVPackBody(parseSuccess);
  if (!parseSuccess) {
    // error message generated in parseVPackBody
    return;
  }

  if (!body.isObject()) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                  "expecting a JSON object as body");
    return;
  }

  std::string queryString =
      VelocyPackHelper::checkAndGetStringValue(body, "query");

  auto origin = transaction::OperationOriginAQL{"parsing AQL query"};
  auto query =
      Query::create(transaction::StandaloneContext::create(_vocbase, origin),
                    QueryString(std::move(queryString)), nullptr);
  auto parseResult = query->parse();

  if (parseResult.result.fail()) {
    generateError(parseResult.result);
    return;
  }

  VPackBuilder result;
  {
    VPackObjectBuilder b(&result);
    result.add(StaticStrings::Error, VPackValue(false));
    result.add(StaticStrings::Code, VPackValue((int)rest::ResponseCode::OK));
    result.add("parsed", VPackValue(true));

    result.add("collections", VPackValue(VPackValueType::Array));
    for (auto const& it : parseResult.collectionNames) {
      result.add(VPackValue(it));
    }
    result.close();  // collections

    result.add("bindVars", VPackValue(VPackValueType::Array));
    for (auto const& it : parseResult.bindParameters) {
      result.add(VPackValue(it));
    }
    result.close();  // bindVars

    result.add("ast", parseResult.data->slice());

    if (parseResult.extra && parseResult.extra->slice().hasKey("warnings")) {
      result.add("warnings", parseResult.extra->slice().get("warnings"));
    } else {
      result.add("warnings", VPackSlice::emptyArraySlice());
    }
  }

  generateResult(rest::ResponseCode::OK, result.slice());
}

/// @brief returns the short id of the server which should handle this request
ResultT<std::pair<std::string, bool>> RestQueryHandler::forwardingTarget() {
  TRI_ASSERT(ServerState::instance()->isCoordinator());

  auto base = RestVocbaseBaseHandler::forwardingTarget();
  if (base.ok() && !std::get<0>(base.get()).empty()) {
    return base;
  }

  if (_request->requestType() == RequestType::DELETE_REQ) {
    // kill operation
    auto const& suffixes = _request->suffixes();
    TRI_ASSERT(suffixes.size() >= 1);
    auto const& id = suffixes[0];
    if (id != "slow") {
      uint64_t tick = basics::StringUtils::uint64(id);
      uint32_t sourceServer = TRI_ExtractServerIdFromTick(tick);
      if (sourceServer != ServerState::instance()->getShortId()) {
        auto& ci = server().getFeature<ClusterFeature>().clusterInfo();
        auto coordinatorId = ci.getCoordinatorByShortID(sourceServer);
        if (coordinatorId.empty()) {
          return ResultT<std::pair<std::string, bool>>::error(
              TRI_ERROR_QUERY_NOT_FOUND,
              "cannot find target server for query id");
        }
        return {std::make_pair(std::move(coordinatorId), false)};
      }
    }
  }

  return {std::make_pair(StaticStrings::Empty, false)};
}
