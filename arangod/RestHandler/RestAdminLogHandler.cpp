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

#include "RestAdminLogHandler.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Basics/StringUtils.h"
#include "Basics/conversions.h"
#include "Cluster/ClusterFeature.h"
#include "Cluster/ClusterInfo.h"
#include "Cluster/ServerState.h"
#include "Inspection/VPack.h"
#include "Logger/LogLevel.h"
#include "Logger/Logger.h"
#include "Logger/LogTopic.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "Network/Methods.h"
#include "Network/NetworkFeature.h"
#include "Network/Utils.h"
#include "RestServer/LogBufferFeature.h"
#include "Utils/ExecContext.h"

#include <Async/async.h>
#include <absl/strings/str_cat.h>
#include <velocypack/Builder.h>
#include <velocypack/Iterator.h>
#include <velocypack/Slice.h>

namespace arangodb {

using namespace basics;

namespace {

using TopicLevels = std::unordered_map<LogTopic*, LogLevel>;

bool isAuditTopic(LogTopic const& topic) {
  return topic.name().starts_with("audit-");
}

void logAuditTopicLevelChanges(TopicLevels const& before,
                               TopicLevels const& after,
                               std::string_view appender) {
  for (auto const& [topic, level] : after) {
    if (!isAuditTopic(*topic)) {
      continue;
    }
    auto it = before.find(topic);
    if (it != before.end() && it->second == level) {
      continue;
    }
    LOG_SECURITY(
        "f7bf7", INFO, Logger::CONFIG,
        LogSecurity::AuditLogAccess | LogSecurity::ConfigurationChanges)
        << "log level of audit topic '" << topic->name() << "' for " << appender
        << " changed from '"
        << (it == before.end() ? std::string_view{"unknown"}
                               : Logger::translateLogLevel(it->second))
        << "' to '" << Logger::translateLogLevel(level) << "' by user '"
        << ExecContext::current().user() << "'";
  }
}

// Compares snapshots taken before and after a log level change, because the
// various request formats (plain string, "all", per-appender, reset) make it
// impractical to derive the affected audit topics from the request itself.
void logAuditTopicLevelChanges(AppendersLogLevelConfig const& before,
                               AppendersLogLevelConfig const& after) {
  logAuditTopicLevelChanges(before.global.topics, after.global.topics,
                            "all appenders");
  for (auto const& [definition, levels] : after.appenders) {
    auto it = before.appenders.find(definition);
    logAuditTopicLevelChanges(
        it == before.appenders.end() ? TopicLevels{} : it->second.topics,
        levels.topics, absl::StrCat("appender '", definition, "'"));
  }
}

VPackBuilder currentStructuredLogParams() {
  VPackBuilder builder;
  {
    VPackObjectBuilder guard(&builder);
    for (auto const& param : Logger::structuredLogParams()) {
      builder.add(param, VPackValue(true));
    }
  }
  return builder;
}

}  // namespace

RestAdminLogHandler::RestAdminLogHandler(
    application_features::ApplicationServer& server, GeneralRequest* request,
    GeneralResponse* response, LogApiOptions const* logApiOptions)
    : RestBaseHandler(server, request, response),
      _logApiOptions(*logApiOptions),
      _logBufferFeature(server.getFeature<LogBufferFeature>()),
      _clusterFeature(server.getFeature<ClusterFeature>()),
      _connectionPool(server.getFeature<NetworkFeature>().pool()) {}

arangodb::Result RestAdminLogHandler::verifyPermitted(RequestType const type) {
  if (!_logApiOptions.apiEnabled) {
    return arangodb::Result(TRI_ERROR_HTTP_FORBIDDEN, "log API is disabled");
  }

  // do we have admin rights (if rights are active)
  if (_logApiOptions.apiSwitch == "jwt") {
    if (!ExecContext::current().isSuperuserOrDisabled()) {
      return arangodb::Result(TRI_ERROR_HTTP_FORBIDDEN,
                              "you need super user rights for log operations");
    }
  } else {
    if (type == RequestType::GET) {
      if (auto r = ExecContext::current().canUseAdminAction(
              auth::perms::AdminReadLogs{});
          r.fail()) {
        return r;
      }
    } else {
      // Please note that this means that both `clearLogs` as well as
      // setting logs levels is allowed by AdminSetLogLevel!
      if (auto r = ExecContext::current().canUseAdminAction(
              auth::perms::AdminSetLogLevel{});
          r.fail()) {
        return r;
      }
    }
  }

  return arangodb::Result();
}

// Mounted at /_admin/log (prefix)
auto RestAdminLogHandler::executeAsync() -> futures::Future<futures::Unit> {
  auto const type = _request->requestType();
  auto result = verifyPermitted(type);
  if (!result.ok()) {
    generateError(rest::ResponseCode::FORBIDDEN, result.errorNumber(),
                  result.errorMessage());
    co_return;
  }

  auto const& suffixes = _request->suffixes();

  if (type == rest::RequestType::DELETE_REQ) {
    if (suffixes.empty()) {
      generateError(rest::ResponseCode::GONE, TRI_ERROR_HTTP_GONE,
                    "This endpoint has been removed. Please use DELETE "
                    "`/_admin/log/entries` instead.");
    } else if (suffixes.size() == 1 && suffixes[0] == "entries") {
      clearLogs();
    } else if (suffixes.size() == 1 && suffixes[0] == "level") {
      // reset log levels to defaults
      co_await handleLogLevel();
    } else {
      generateError(rest::ResponseCode::BAD,
                    TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES,
                    "superfluous suffix, expecting /_admin/log/<suffix>, "
                    "where suffix can be either 'entries' or 'level'");
    }
  } else if (type == rest::RequestType::GET) {
    if (suffixes.empty()) {
      generateError(rest::ResponseCode::GONE, TRI_ERROR_HTTP_GONE,
                    "This endpoint has been removed. Please use GET "
                    "`/_admin/log/entries` instead.");
    } else if (suffixes.size() == 1 && suffixes[0] == "entries") {
      co_await reportLogs();
    } else if (suffixes.size() == 1 && suffixes[0] == "level") {
      co_await handleLogLevel();
    } else if (suffixes.size() == 1 && suffixes[0] == "structured") {
      handleLogStructuredParams();
    } else {
      generateError(
          rest::ResponseCode::BAD, TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES,
          "superfluous suffix, expecting /_admin/log/<suffix>, "
          "where suffix can be either 'entries', 'level' or 'structured'");
    }
  } else if (type == rest::RequestType::PUT) {
    if (suffixes.size() == 1) {
      if (suffixes[0] == "level") {
        co_await handleLogLevel();
      } else if (suffixes[0] == "structured") {
        handleLogStructuredParams();
      } else {
        generateError(rest::ResponseCode::BAD,
                      TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES,
                      "superfluous suffix, expecting /_admin/log/<suffix>, "
                      "where suffix can be either 'level' or 'structured'");
      }
    } else {  // error handling
      if (suffixes.empty()) {
        generateError(rest::ResponseCode::BAD,
                      TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES,
                      "provide a suffix, expecting /_admin/log/<suffix>, "
                      "where suffix can be either 'level' or 'structured'");
      } else {
        generateError(rest::ResponseCode::BAD,
                      TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES,
                      "superfluous suffix, expecting /_admin/log/<suffix>, "
                      "where suffix can be either 'level' or 'structured'");
      }
    }
  } else if (type == rest::RequestType::POST && suffixes.size() == 0) {
    co_await handleLogWrite();
  } else {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
  }
  co_return;
}

void RestAdminLogHandler::clearLogs() {
  _logBufferFeature.clear();
  generateOk(rest::ResponseCode::OK, VPackSlice::emptyObjectSlice());
}

auto RestAdminLogHandler::reportLogs() -> async<void> {
  bool foundServerIdParameter;
  std::string const& serverId =
      _request->value("serverId", foundServerIdParameter);

  if (ServerState::instance()->isCoordinator() && foundServerIdParameter) {
    if (serverId != ServerState::instance()->getId()) {
      // not ourselves! - need to pass through the request
      auto& ci = _clusterFeature.clusterInfo();

      bool found = false;
      for (auto const& srv : ci.getServers()) {
        // validate if server id exists
        if (srv.first == serverId) {
          found = true;
          break;
        }
      }

      if (!found) {
        generateError(rest::ResponseCode::NOT_FOUND,
                      TRI_ERROR_HTTP_BAD_PARAMETER,
                      "unknown serverId supplied.");
        co_return;
      }

      if (_connectionPool == nullptr) {
        THROW_ARANGO_EXCEPTION(TRI_ERROR_SHUTTING_DOWN);
      }

      network::RequestOptions options;
      options.timeout = network::Timeout(30.0);
      options.database = _request->databaseName();
      options.parameters = _request->parameters();

      auto r = co_await network::sendRequestRetry(
          _connectionPool, "server:" + serverId, fuerte::RestVerb::Get,
          _request->requestPath(), VPackBuffer<uint8_t>{}, options);

      if (r.fail()) {
        generateError(r.combinedResult());
      } else {
        generateResult(rest::ResponseCode::OK, r.slice());
      }

      co_return;
    }
  }

  // check the maximal log level to report
  bool found1;
  std::string const& upto =
      StringUtils::tolower(_request->value("upto", found1));

  bool found2;
  std::string const& lvl =
      StringUtils::tolower(_request->value("level", found2));

  LogLevel ul = LogLevel::INFO;
  bool useUpto = true;
  std::string logLevel;

  // prefer level over upto
  if (found2) {
    logLevel = lvl;
    useUpto = false;
  } else if (found1) {
    logLevel = upto;
    useUpto = true;
  }

  if (found1 || found2) {
    // translate from number into log level
    if (logLevel.size() == 1 && logLevel[0] >= '0' && logLevel[0] <= '5') {
      static_assert(static_cast<int>(LogLevel::FATAL) == 1);
      static_assert(static_cast<int>(LogLevel::ERR) == 2);
      static_assert(static_cast<int>(LogLevel::WARN) == 3);
      static_assert(static_cast<int>(LogLevel::INFO) == 4);
      static_assert(static_cast<int>(LogLevel::DEBUG) == 5);
      static_assert(static_cast<int>(LogLevel::TRACE) == 6);
      ul = static_cast<LogLevel>((logLevel[0] - '0') + 1);
    } else {
      bool isValid = Logger::translateLogLevel(logLevel, true, ul);
      if (!isValid) {
        generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                      absl::StrCat("unknown '", (found2 ? "level" : "upto"),
                                   "' log level: '", logLevel, "'"));
        co_return;
      }
    }
  }

  // check the starting position
  uint64_t start = 0;

  bool found;
  std::string const& s = _request->value("start", found);

  if (found) {
    start = StringUtils::uint64(s);
  }

  // check the offset
  int64_t offset = 0;
  std::string const& o = _request->value("offset", found);

  if (found) {
    offset = StringUtils::int64(o);
  }

  // check the size
  uint64_t size = (uint64_t)-1;
  std::string const& si = _request->value("size", found);

  if (found) {
    size = StringUtils::uint64(si);
  }

  // check the search criteria
  std::string const& searchString = _request->value("search");
  // generate result
  std::vector<LogBuffer> entries =
      _logBufferFeature.entries(ul, start, useUpto, searchString);

  // check the sort direction
  std::string const& sortdir = StringUtils::tolower(_request->value("sort"));
  if (sortdir == "desc") {
    std::reverse(entries.begin(), entries.end());
  }

  VPackBuilder result;

  size_t beginIndex = 0;
  if (offset > 0) {
    beginIndex += static_cast<uint64_t>(offset);
    beginIndex = std::min<size_t>(beginIndex, entries.size());
  }

  result.openObject();
  result.add("total", VPackValue(entries.size()));

  result.add("messages", VPackValue(VPackValueType::Array));
  for (size_t i = beginIndex; i < entries.size(); ++i) {
    if (i - beginIndex >= size) {
      // produced enough results
      break;
    }
    auto& buf = entries[i];

    result.openObject();
    result.add("id", VPackValue(buf._id));
    result.add("topic", VPackValue(LogTopic::lookup(buf._topicId)));
    LogLevel lvl =
        (buf._level == LogLevel::DEFAULT ? LogLevel::INFO : buf._level);
    result.add("level", VPackValue(Logger::translateLogLevel(lvl)));
    result.add("date", VPackValue(TRI_StringTimeStamp(
                           buf._timestamp, Logger::getUseLocalTime())));
    result.add("message", VPackValue(buf._message));
    result.close();
  }

  result.close();  // messages
  result.close();  // result

  generateResult(rest::ResponseCode::OK, result.slice());
  co_return;
}

auto RestAdminLogHandler::handleLogLevel() -> async<void> {
  std::vector<std::string> const& suffixes = _request->suffixes();
  // was validated earlier
  TRI_ASSERT(!suffixes.empty());

  if (suffixes[0] != "level") {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES,
                  "superfluous suffix, expecting /_admin/log/level");
    co_return;
  }

  bool foundServerIdParameter;
  std::string const& serverId =
      _request->value("serverId", foundServerIdParameter);

  if (ServerState::instance()->isCoordinator() && foundServerIdParameter) {
    if (serverId != ServerState::instance()->getId()) {
      // not ourselves! - need to pass through the request
      auto& ci = _clusterFeature.clusterInfo();

      bool found = false;
      for (auto const& srv : ci.getServers()) {
        // validate if server id exists
        if (srv.first == serverId) {
          found = true;
          break;
        }
      }

      if (!found) {
        generateError(rest::ResponseCode::NOT_FOUND,
                      TRI_ERROR_HTTP_BAD_PARAMETER,
                      "unknown serverId supplied.");
        co_return;
      }

      if (_connectionPool == nullptr) {
        THROW_ARANGO_EXCEPTION(TRI_ERROR_SHUTTING_DOWN);
      }

      network::RequestOptions options;
      options.timeout = network::Timeout(30.0);
      options.database = _request->databaseName();
      options.parameters = _request->parameters();

      auto requestType = fuerte::from_string(
          GeneralRequest::translateMethod(_request->requestType()));

      auto body = std::invoke([&]() -> std::optional<VPackBuffer<uint8_t>> {
        if (_request->requestType() == rest::RequestType::GET ||
            _request->requestType() == rest::RequestType::DELETE_REQ) {
          return VPackBuffer<uint8_t>{};
        }

        bool parseSuccess = false;
        VPackSlice slice = this->parseVPackBody(parseSuccess);
        if (!parseSuccess) {
          return std::nullopt;  // error message generated in parseVPackBody
        }
        auto buffer = VPackBuffer<uint8_t>{};
        buffer.append(slice.start(), slice.byteSize());
        return buffer;
      });

      if (!body.has_value()) {
        co_return;  // error message from vpack parser
      }

      auto r = co_await network::sendRequestRetry(
          _connectionPool, "server:" + serverId, requestType,
          _request->requestPath(), std::move(*body), options);
      if (r.fail()) {
        generateError(r.combinedResult());
      } else {
        // the target server only sees the cluster-internal user, so this is
        // the only place where the requesting user can be recorded. The old
        // levels are only known there and are logged by the target server.
        LOG_SECURITY_IF("59cae", INFO, Logger::CONFIG,
                        LogSecurity::ConfigurationChanges,
                        _request->requestType() != rest::RequestType::GET)
            << "log levels of server '" << serverId << "' changed by user '"
            << ExecContext::current().user() << "' via "
            << GeneralRequest::translateMethod(_request->requestType()) << " "
            << _request->fullUrl()
            << ", new log levels: " << r.slice().toJson();
        generateResult(rest::ResponseCode::OK, r.slice());
      }
      co_return;
    }
  }

  auto withAppenders =
      basics::StringUtils::tolower(_request->value("withAppenders")) == "true";

  auto getLogLevels = [withAppenders]() {
    auto buildResult = [](auto const& config) {
      VPackBuilder builder;
      velocypack::serialize(builder, config);
      return builder;
    };
    if (withAppenders) {
      return buildResult(Logger::getAppendersConfig());
    } else {
      return buildResult(Logger::getLogLevels());
    }
  };

  auto const type = _request->requestType();
  if (type == rest::RequestType::GET) {
    // report log level
    VPackBuilder builder = getLogLevels();
    generateResult(rest::ResponseCode::OK, builder.slice());
  } else if (type == rest::RequestType::PUT) {
    // set log level
    auto const levelsBefore = Logger::getAppendersConfig();
    VPackBuilder const oldLogLevels = getLogLevels();
    bool parseSuccess = false;
    VPackSlice slice = this->parseVPackBody(parseSuccess);
    if (!parseSuccess) {
      co_return;  // error message generated in parseVPackBody
    }

    if (slice.isString()) {
      Logger::setLogLevel(slice.copyString());
    } else if (slice.isObject()) {
      auto parseConfig = [&](auto& config) {
        if (auto res = velocypack::deserializeWithStatus(slice, config);
            !res.ok()) {
          auto msg = absl::StrCat("Failed to update log levels: ", res.error());
          if (!res.path().empty()) {
            msg = absl::StrCat(msg, " at path ", res.path());
          }
          generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                        msg);
          return false;
        }
        return true;
      };

      if (withAppenders) {
        AppendersLogLevelConfig config;
        if (!parseConfig(config)) {
          co_return;
        }

        auto res = Logger::setLogLevel(config);
        if (res.fail()) {
          generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
                        absl::StrCat("Failed to update log levels: ",
                                     res.errorMessage()));
          co_return;
        }
      } else {
        LogLevels config;
        if (!parseConfig(config)) {
          co_return;
        }
        Logger::setLogLevel(config);
      }
    }

    logAuditTopicLevelChanges(levelsBefore, Logger::getAppendersConfig());

    // now report current log levels
    VPackBuilder builder = getLogLevels();
    LOG_SECURITY("205fc", INFO, Logger::CONFIG,
                 LogSecurity::ConfigurationChanges)
        << "log levels changed by user '" << ExecContext::current().user()
        << "', requested: " << slice.toJson()
        << ", old log levels: " << oldLogLevels.slice().toJson()
        << ", new log levels: " << builder.slice().toJson();
    generateResult(rest::ResponseCode::OK, builder.slice());
  } else if (type == rest::RequestType::DELETE_REQ) {
    auto const levelsBefore = Logger::getAppendersConfig();
    VPackBuilder const oldLogLevels = getLogLevels();
    Logger::resetLevelsToDefault();
    logAuditTopicLevelChanges(levelsBefore, Logger::getAppendersConfig());

    // now report resetted log levels
    VPackBuilder builder = getLogLevels();
    LOG_SECURITY("095e0", INFO, Logger::CONFIG,
                 LogSecurity::ConfigurationChanges)
        << "log levels reset to defaults by user '"
        << ExecContext::current().user()
        << "', old log levels: " << oldLogLevels.slice().toJson()
        << ", new log levels: " << builder.slice().toJson();
    generateResult(rest::ResponseCode::OK, builder.slice());
  } else {
    // invalid method
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
  }
}

auto RestAdminLogHandler::handleLogWrite() -> async<void> {
  bool parseSuccess = false;
  VPackSlice slice = this->parseVPackBody(parseSuccess);
  if (!parseSuccess) {
    co_return;
  }
  parseSuccess = false;
  if (slice.isArray()) {
    for (VPackSlice logLine : VPackArrayIterator(slice)) {
      auto logId = logLine.get("ID").stringView();
      auto logLevel = logLine.get("level").stringView();
      std::string prefix;
      if (logLevel.compare("fatal") == 0) {
        prefix = "FATAL! ";
      } else if (logLevel.compare("error") != 0 &&
                 logLevel.compare("warning") != 0 &&
                 logLevel.compare("warn") != 0 &&
                 logLevel.compare("info") != 0 &&
                 logLevel.compare("debug") != 0 &&
                 logLevel.compare("trace") != 0) {
        // invalid log level
        prefix = logLevel;
        prefix += "!";
      }
      auto logTopic = logLine.get("topic").stringView();
      auto logMessage = logLine.get("message").stringView();
      LogTopic const* topicPtr =
          logTopic.empty() ? nullptr : LogTopic::lookup(logTopic);
      LogTopic const& topic = (topicPtr != nullptr) ? *topicPtr : Logger::FIXME;
      auto logMessageS = [&](auto const& message, auto const& logId) {
        if (logLevel.compare("fatal") == 0) {
          LOG_TOPIC(logId, FATAL, topic) << prefix << message;
        } else if (logLevel.compare("error") == 0) {
          LOG_TOPIC(logId, ERR, topic) << prefix << message;
        } else if (logLevel.compare("warning") == 0 ||
                   logLevel.compare("warn") == 0) {
          LOG_TOPIC(logId, WARN, topic) << prefix << message;
        } else if (logLevel.compare("info") == 0) {
          LOG_TOPIC(logId, INFO, topic) << prefix << message;
        } else if (logLevel.compare("debug") == 0) {
          LOG_TOPIC(logId, DEBUG, topic) << prefix << message;
        } else if (logLevel.compare("trace") == 0) {
          LOG_TOPIC(logId, TRACE, topic) << prefix << message;
        } else {
          LOG_TOPIC(logId, WARN, topic) << prefix << message;
        }
      };
      logMessageS(logMessage, logId);
    }
    parseSuccess = true;
  }
  if (!parseSuccess) {
    generateError(rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER);
  } else {
    velocypack::Builder body;

    generateResult(rest::ResponseCode::ACCEPTED, body.slice());
  }
  co_return;
}

void RestAdminLogHandler::handleLogStructuredParams() {
  auto const type = _request->requestType();

  if (type == rest::RequestType::GET) {
    VPackBuilder builder = currentStructuredLogParams();
    generateResult(rest::ResponseCode::OK, builder.slice());
  } else if (type == rest::RequestType::PUT) {
    // set log level
    bool parseSuccess = false;
    VPackSlice slice = this->parseVPackBody(parseSuccess);
    if (!parseSuccess) {
      return;  // error message generated in parseVPackBody
    }

    VPackBuilder const oldParams = currentStructuredLogParams();
    if (slice.isObject()) {
      std::unordered_map<std::string, bool> paramsAndValues;
      for (auto it : VPackObjectIterator(slice)) {
        if (it.value.isBoolean()) {
          paramsAndValues.try_emplace(it.key.copyString(),
                                      it.value.getBoolean());
        }
      }
      Logger::setLogStructuredParams(paramsAndValues);
    }

    VPackBuilder builder = currentStructuredLogParams();

    LOG_SECURITY("2a576", INFO, Logger::CONFIG,
                 LogSecurity::ConfigurationChanges)
        << "structured log parameters changed by user '"
        << ExecContext::current().user() << "', requested: " << slice.toJson()
        << ", old parameters: " << oldParams.slice().toJson()
        << ", new parameters: " << builder.slice().toJson();

    generateResult(rest::ResponseCode::OK, builder.slice());
  } else {
    // invalid method
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
  }
}

}  // namespace arangodb
