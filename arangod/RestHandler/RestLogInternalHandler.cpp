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

#include "RestLogInternalHandler.h"

#include "Inspection/VPack.h"
#include "Replication2/ReplicatedLog/NetworkMessages.h"
#include "Replication2/ReplicatedLog/LogLeader.h"
#include "VocBase/vocbase.h"

#include "absl/strings/str_cat.h"

#include <Async/async.h>

using namespace arangodb;
using namespace arangodb::replication2;

RestLogInternalHandler::RestLogInternalHandler(
    application_features::ApplicationServer& server, GeneralRequest* req,
    GeneralResponse* resp)
    : RestVocbaseBaseHandler(server, req, resp) {}
RestLogInternalHandler::~RestLogInternalHandler() = default;

// Mounted at /_api/log-internal (prefix, only when replication2 is enabled and
// in cluster mode)
auto RestLogInternalHandler::executeAsync() -> futures::Future<futures::Unit> {
  // for now required admin access to the database
  if (!ExecContext::current().isSuperuserOrDisabledForPrivilegedOperation()) {
    generateError(rest::ResponseCode::FORBIDDEN, TRI_ERROR_HTTP_FORBIDDEN);
    co_return;
  }

  if (_request->requestType() != rest::RequestType::POST) {
    generateError(rest::ResponseCode::METHOD_NOT_ALLOWED,
                  TRI_ERROR_HTTP_METHOD_NOT_ALLOWED);
    co_return;
  }

  std::vector<std::string> const& suffixes = _request->decodedSuffixes();
  if (suffixes.size() == 2) {
    if (suffixes[1] == "update-snapshot-status") {
      handleUpdateSnapshotStatus();
      co_return;
    } else if (suffixes[1] == "append-entries") {
      co_await handleAppendEntries();
      co_return;
    }
  }

  generateError(
      rest::ResponseCode::BAD, TRI_ERROR_HTTP_BAD_PARAMETER,
      "expect POST "
      "/_api/log-internal/<log-id>/[append-entries|update-snapshot-status]");
  co_return;
}

auto RestLogInternalHandler::handleAppendEntries() -> async<void> {
  std::vector<std::string> const& suffixes = _request->suffixes();
  bool parseSuccess = false;
  VPackSlice body = this->parseVPackBody(parseSuccess);
  if (!parseSuccess) {  // error message generated in parseVPackBody
    co_return;
  }

  LogId logId{basics::StringUtils::uint64(suffixes[0])};
  auto request = replicated_log::AppendEntriesRequest::fromVelocyPack(body);
  auto res =
      co_await _vocbase.getReplicatedLogFollowerById(logId)->appendEntries(
          request);

  VPackBuilder builder;
  res.toVelocyPack(builder);
  // TODO fix the result type here. Currently we always return the error under
  //      the `result` field. Maybe we want to change the HTTP status code as
  //      well? Don't forget to update the deserializer that reads the response!
  generateOk(rest::ResponseCode::ACCEPTED, builder.slice());

  co_return;
}

void RestLogInternalHandler::handleUpdateSnapshotStatus() {
  auto const& suffixes = _request->suffixes();
  auto maybeLogId = LogId::fromString(suffixes[0]);
  if (!maybeLogId.has_value()) {
    generateError(Result(TRI_ERROR_HTTP_BAD_PARAMETER,
                         absl::StrCat("Not a log id: ", suffixes[0])));
    return;
  }
  auto logId = *maybeLogId;
  auto participant = _request->value("follower");
  bool parseSuccess = false;
  VPackSlice body = this->parseVPackBody(parseSuccess);
  if (!parseSuccess) {  // error message generated in parseVPackBody
    return;
  }
  auto report =
      velocypack::deserialize<replicated_log::SnapshotAvailableReport>(body);
  auto res = std::dynamic_pointer_cast<replicated_log::LogLeader>(
                 _vocbase.getReplicatedLogLeaderById(logId))
                 ->setSnapshotAvailable(participant, report);
  if (res.fail()) {
    generateError(res);
  } else {
    generateOk(rest::ResponseCode::OK, VPackSlice::noneSlice());
  }
}
