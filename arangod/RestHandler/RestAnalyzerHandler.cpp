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

#include "RestAnalyzerHandler.h"

#include <string_view>

#include <absl/strings/str_cat.h>

#include <velocypack/Iterator.h>
#include <velocypack/Parser.h>

#include "Basics/StringUtils.h"
#include "ApplicationFeatures/ApplicationServer.h"
#include "Cluster/ClusterTypes.h"
#include "Cluster/ServerState.h"
#include "IResearch/IResearchAnalyzerFeature.h"
#include "IResearch/IResearchCommon.h"
#include "IResearch/VelocyPackHelper.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "RestServer/DatabaseFeature.h"
#include "RestServer/SystemDatabaseFeature.h"
#include "Utilities/NameValidator.h"
#include "Utils/ExecContext.h"
#include "VocBase/vocbase.h"

namespace {
constexpr std::string_view moduleName("analyzers management");
}

namespace arangodb {
namespace iresearch {

RestAnalyzerHandler::RestAnalyzerHandler(
    application_features::ApplicationServer& server, GeneralRequest* request,
    GeneralResponse* response)
    : RestVocbaseBaseHandler(server, request, response) {}

void RestAnalyzerHandler::createAnalyzer(  // create
    IResearchAnalyzerFeature& analyzers) {
  TRI_ASSERT(_request);  // ensured by execute()

  bool success = false;
  auto body = parseVPackBody(success);

  if (!success) {
    return;  // parseVPackBody(...) calls generateError(...)
  }

  if (body.isEmptyObject()) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_CORRUPTED_JSON);
    return;
  }

  if (!body.isObject()) {
    generateError(Result(
        TRI_ERROR_BAD_PARAMETER,
        "expecting body to be of the form { name: <string>, type: <string>[, "
        "properties: <object|string>[, features: <string-array>]] }"));

    return;
  }

  auto nameSlice = body.get(StaticStrings::AnalyzerNameField);

  if (!nameSlice.isString()) {
    generateError(Result(TRI_ERROR_BAD_PARAMETER,
                         "invalid 'name', expecting body to be of the form { "
                         "name: <string>, type: <string>[, properties: "
                         "<object|string>[, features: <string-array>]] }"));

    return;
  }
  LOG_SECURITY_IF("b6a07", DEBUG, Logger::VIEWS,
                  LogSecurity::ConfigurationChanges,
                  ServerState::instance()->isSingleServerOrCoordinator())
      << "ddl: create analyzer requested, analyzer '" << nameSlice.stringView()
      << "', database '" << _vocbase.name() << "', user '" << _context.user()
      << "'";
  auto splittedAnalyzerName =
      IResearchAnalyzerFeature::splitAnalyzerName(getStringRef(nameSlice));
  if (!IResearchAnalyzerFeature::analyzerReachableFromDb(
          splittedAnalyzerName.first, _vocbase.name())) {
    generateError(arangodb::Result(
        TRI_ERROR_FORBIDDEN,
        "Database in analyzer name does not match current database"));
    return;
  }

  bool extendedNames = server().getFeature<DatabaseFeature>().extendedNames();
  if (AnalyzerNameValidator::validateName(extendedNames,
                                          splittedAnalyzerName.second)
          .fail()) {
    generateError(Result(
        TRI_ERROR_BAD_PARAMETER,
        "invalid characters in analyzer name '" +
            static_cast<std::string>(splittedAnalyzerName.second) + "'"));
    return;
  }

  auto name = IResearchAnalyzerFeature::normalize(splittedAnalyzerName.second,
                                                  _vocbase.name());

  std::string_view type;
  auto typeSlice = body.get(StaticStrings::AnalyzerTypeField);

  if (!typeSlice.isString()) {
    generateError(
        arangodb::Result(TRI_ERROR_BAD_PARAMETER,
                         "invalid 'type', expecting body to be of the form { "
                         "name: <string>, type: <string>[, properties: "
                         "<object|string>[, features: <string-array>]] }"));

    return;
  }

  type = getStringRef(typeSlice);

  std::shared_ptr<VPackBuilder> propertiesFromStringBuilder;
  auto properties = body.get(StaticStrings::AnalyzerPropertiesField);
  if (properties.isString()) {  // string still could be parsed to an object
    auto string_ref = getStringRef(properties);
    propertiesFromStringBuilder = arangodb::velocypack::Parser::fromJson(
        string_ref.data(), string_ref.size());
    properties = propertiesFromStringBuilder->slice();
  }

  if (!properties.isNone() && !properties.isObject()) {  // optional parameter
    generateError(
        arangodb::Result(TRI_ERROR_BAD_PARAMETER,
                         "invalid 'properties', expecting body to be of the "
                         "form { name: <string>, type: <string>[, properties: "
                         "<object>[, features: <string-array>]] }"));
    return;
  }

  Features features;

  if (body.hasKey(
          StaticStrings::AnalyzerFeaturesField)) {  // optional parameter
    auto featuresSlice = body.get(StaticStrings::AnalyzerFeaturesField);
    auto featuresRes = features.fromVelocyPack(featuresSlice);
    if (featuresRes.fail()) {
      generateError(arangodb::Result(
          TRI_ERROR_BAD_PARAMETER,
          std::string("invalid value in 'features' ")
                  .append(featuresRes.errorMessage()) +
              " expecting body to be of the form{"
              "name: <string>, type: <string>[, properties: <object>[, "
              "features: <string-array>]] }"));
      return;
    }
  }

  // ...........................................................................
  // end of parameter parsing
  // ...........................................................................

  if (auto r =
          IResearchAnalyzerFeature::canUse(name, AnalyzerAccessLevel::Modify);
      r.fail()) {
    generateError(r);
    return;
  }

  IResearchAnalyzerFeature::EmplaceResult result;
  auto res = analyzers.emplace(result, name, type, properties,
                               transaction::OperationOriginREST{::moduleName},
                               features);

  if (res.fail()) {
    generateError(res);
    return;
  }

  if (!result.first) {
    generateError(
        arangodb::rest::ResponseCode::BAD, TRI_errno(),
        std::string("failure while creating analyzer: ") + body.toString());
    return;
  }

  auto pool = result.first;
  arangodb::velocypack::Builder builder;

  pool->toVelocyPack(builder, false);

  generateResult(result.second  // new analyzer v.s. existing analyzer
                     ? arangodb::rest::ResponseCode::CREATED
                     : arangodb::rest::ResponseCode::OK,
                 builder.slice()  // analyzer definition
  );
}

// Mounted at /_api/analyzer (prefix)
arangodb::RestStatus RestAnalyzerHandler::execute() {
  if (!_request) {
    generateError(arangodb::rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_BAD_PARAMETER);
    return arangodb::RestStatus::DONE;
  }

  TRI_ASSERT(server().hasFeature<IResearchAnalyzerFeature>());
  auto& analyzers = server().getFeature<IResearchAnalyzerFeature>();

  auto& suffixes = _request->suffixes();
  auto const type = _request->requestType();
  bool const logsSecurity =
      ServerState::instance()->isSingleServerOrCoordinator();

  LOG_SECURITY_IF("3f4c8", DEBUG, Logger::VIEWS,
                  LogSecurity::ConfigurationChanges,
                  logsSecurity && type == rest::RequestType::DELETE_REQ &&
                      suffixes.size() == 1)
      << "ddl: drop analyzer requested, analyzer '"
      << (suffixes.empty() ? std::string{}
                           : basics::StringUtils::urlDecode(suffixes[0]))
      << "', database '" << _vocbase.name() << "', user '" << _context.user()
      << "'";
  LOG_SECURITY_IF(
      "8d0e6", DEBUG, Logger::VIEWS, LogSecurity::DataAccess,
      logsSecurity && type == rest::RequestType::GET && suffixes.size() <= 1)
      << "ddl-read: "
      << (suffixes.empty()
              ? std::string{"list analyzers requested"}
              : absl::StrCat("read analyzer requested, analyzer '",
                             basics::StringUtils::urlDecode(suffixes[0]), "'"))
      << ", database '" << _vocbase.name() << "', user '" << _context.user()
      << "'";

  switch (type) {
    case arangodb::rest::RequestType::DELETE_REQ:
      if (suffixes.size() == 1) {
        auto name = arangodb::basics::StringUtils::urlDecode(suffixes[0]);
        auto force = _request->parsedValue("force", false);
        removeAnalyzer(analyzers, name, force);
        return arangodb::RestStatus::DONE;
      }
      generateError(arangodb::rest::ResponseCode::BAD, TRI_ERROR_BAD_PARAMETER,
                    std::string("expecting DELETE ")
                        .append(ANALYZER_PATH)
                        .append("/<analyzer-name>[?force=true]"));
      return arangodb::RestStatus::DONE;

    case arangodb::rest::RequestType::GET:
      if (suffixes.empty()) {
        getAnalyzers(analyzers);
        return arangodb::RestStatus::DONE;
      }
      if (suffixes.size() == 1) {
        auto name = arangodb::basics::StringUtils::urlDecode(suffixes[0]);
        getAnalyzer(analyzers, name);
        return arangodb::RestStatus::DONE;
      }
      generateError(arangodb::Result(TRI_ERROR_BAD_PARAMETER,
                                     std::string("expecting GET ")
                                         .append(ANALYZER_PATH)
                                         .append("[/<analyzer-name>]")));
      return arangodb::RestStatus::DONE;

    case arangodb::rest::RequestType::POST:
      if (suffixes.empty()) {
        createAnalyzer(analyzers);
        return arangodb::RestStatus::DONE;
      }
      generateError(arangodb::Result(
          TRI_ERROR_BAD_PARAMETER,
          std::string("expecting POST ").append(ANALYZER_PATH)));
      return arangodb::RestStatus::DONE;

    default:
      generateError(arangodb::Result(TRI_ERROR_HTTP_METHOD_NOT_ALLOWED));
  }
  return arangodb::RestStatus::DONE;
}

void RestAnalyzerHandler::getAnalyzer(IResearchAnalyzerFeature& analyzers,
                                      std::string const& requestedName) {
  auto normalizedName =
      IResearchAnalyzerFeature::normalize(requestedName, _vocbase.name());

  // need to check if analyzer is from current database or from system database
  const auto analyzerVocbase =
      IResearchAnalyzerFeature::extractVocbaseName(normalizedName);
  if (!IResearchAnalyzerFeature::analyzerReachableFromDb(
          analyzerVocbase, _vocbase.name(), true)) {
    std::string errorMessage("Analyzer '");
    errorMessage.append(normalizedName)
        .append("' is not accessible. Only analyzers from current database ('")
        .append(_vocbase.name())
        .append("')");
    if (_vocbase.name() != arangodb::StaticStrings::SystemDatabase) {
      errorMessage.append(" or system database");
    }
    errorMessage.append(" are available");
    generateError(arangodb::Result(TRI_ERROR_FORBIDDEN, errorMessage));
    return;
  }

  if (auto r = IResearchAnalyzerFeature::canUse(normalizedName,
                                                AnalyzerAccessLevel::Read);
      r.fail()) {
    generateError(r);
    return;
  }

  auto pool =
      analyzers.get(normalizedName, QueryAnalyzerRevisions::QUERY_LATEST,
                    transaction::OperationOriginREST{::moduleName});
  if (!pool) {
    generateError(arangodb::Result(
        TRI_ERROR_ARANGO_DOCUMENT_NOT_FOUND,
        std::string("unable to find analyzer: ").append(normalizedName)));
    return;
  }

  arangodb::velocypack::Builder builder;
  pool->toVelocyPack(builder, false);

  // generate result + 'error' field + 'code' field
  // 2nd param must be Builder and not Slice
  generateOk(arangodb::rest::ResponseCode::OK, builder);
}

void RestAnalyzerHandler::getAnalyzers(IResearchAnalyzerFeature& analyzers) {
  // ...........................................................................
  // end of parameter parsing
  // ...........................................................................

  typedef arangodb::iresearch::AnalyzerPool::ptr AnalyzerPoolPtr;
  arangodb::velocypack::Builder builder;
  auto const& execContext = arangodb::ExecContext::current();
  auto visitor = [&builder,
                  &execContext](AnalyzerPoolPtr const& analyzer) -> bool {
    if (!analyzer) {
      return true;  // continue with next analyzer
    }

    // filter out analyzers the current user is not allowed to see
    auto const split =
        IResearchAnalyzerFeature::splitAnalyzerName(analyzer->name());
    if (!irs::IsNull(split.first) &&
        !execContext.canSeeAnalyzer(split.first, split.second).ok()) {
      return true;  // continue with next analyzer
    }

    analyzer->toVelocyPack(builder, false);

    return true;  // continue with next analyzer
  };

  builder.openArray();
  analyzers.visit(visitor, nullptr,
                  transaction::OperationOriginREST{
                      ::moduleName});  // include static analyzers

  // only attempt to read analyzers from a database if we have read access to
  // it; individual analyzers are then filtered via canSeeAnalyzer above
  if (execContext
          .canUseDatabase(_vocbase.name(), arangodb::DatabaseAccessLevel::Read)
          .ok()) {
    analyzers.visit(visitor, &_vocbase,
                    transaction::OperationOriginREST{::moduleName});
  }

  // include analyzers from the system vocbase if possible
  if (server().hasFeature<arangodb::SystemDatabaseFeature>()) {
    auto sysVocbase =
        server().getFeature<arangodb::SystemDatabaseFeature>().use();

    if (sysVocbase                                // have system vocbase
        && sysVocbase->name() != _vocbase.name()  // not same vocbase as current
        && execContext
               .canUseDatabase(sysVocbase->name(),
                               arangodb::DatabaseAccessLevel::Read)
               .ok()) {
      analyzers.visit(visitor, sysVocbase.get(),
                      transaction::OperationOriginREST{::moduleName});
    }
  }

  builder.close();

  // generate result (wrapped inside 'result') + 'error' field + 'code' field
  // 2nd param must be Slice and not Builder
  generateOk(arangodb::rest::ResponseCode::OK, builder.slice());
}

void RestAnalyzerHandler::removeAnalyzer(IResearchAnalyzerFeature& analyzers,
                                         std::string const& requestedName,
                                         bool force) {
  auto splittedAnalyzerName =
      IResearchAnalyzerFeature::splitAnalyzerName(requestedName);
  auto name = splittedAnalyzerName.second;

  bool extendedNames = server().getFeature<DatabaseFeature>().extendedNames();
  if (AnalyzerNameValidator::validateName(extendedNames, name).fail()) {
    generateError(
        arangodb::Result(TRI_ERROR_BAD_PARAMETER,
                         std::string("Invalid characters in analyzer name '")
                             .append(name)
                             .append("'.")));
    return;
  }

  if (!IResearchAnalyzerFeature::analyzerReachableFromDb(
          splittedAnalyzerName.first, _vocbase.name())) {
    generateError(arangodb::Result(
        TRI_ERROR_FORBIDDEN,
        "Database in analyzer name does not match current database"));
    return;
  }

  auto normalizedName =
      IResearchAnalyzerFeature::normalize(name, _vocbase.name());

  if (auto r = IResearchAnalyzerFeature::canUse(normalizedName,
                                                AnalyzerAccessLevel::Modify);
      r.fail()) {
    generateError(r);
    return;
  }

  auto res = analyzers.remove(
      normalizedName, transaction::OperationOriginREST{::moduleName}, force);
  if (!res.ok()) {
    generateError(res);
    return;
  }

  arangodb::velocypack::Builder builder;
  builder.openObject();
  builder.add(StaticStrings::AnalyzerNameField,
              arangodb::velocypack::Value(normalizedName));
  builder.close();

  // generate result + 'error' field + 'code' field
  // 2nd param must be Builder and not Slice
  generateOk(arangodb::rest::ResponseCode::OK, builder);
}

}  // namespace iresearch
}  // namespace arangodb

// -----------------------------------------------------------------------------
// --SECTION--                                                       END-OF-FILE
// -----------------------------------------------------------------------------
