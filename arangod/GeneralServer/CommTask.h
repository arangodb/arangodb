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

#include "Auth/TokenCache.h"
#include "Basics/Result.h"
#include "Cluster/ServerState.h"
#include "Containers/NodeHashMap.h"
#include "GeneralServer/RequestTimingData.h"
#include "Endpoint/ConnectionInfo.h"
#include "Metrics/GaugeCounterGuard.h"
#include "Statistics/ConnectionTimeRecorder.h"

#include <velocypack/Buffer.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>

namespace arangodb {
class ApiRecordingFeature;
class AuthenticationFeature;
class DatabaseFeature;
class ConnectionStatistics;
class GeneralRequest;
class GeneralResponse;
class GeneralServerFeature;
class RbacFeature;
class ServerSecurityFeature;

namespace rest {
class RestHandler;
class GeneralServer;

/// @brief why a client connection is closed. reported in the security log
/// (session management), so it must state which side closed the connection.
enum class ConnectionCloseReason {
  kClientClosed,
  kClientRequestedClose,
  kHttp2SessionEnded,
  kIdleTimeout,
  kServerShutdown,
  // the socket is handed over to a new CommTask, the connection stays open
  kProtocolUpgrade,
  kProtocolError,
  kInternalError,
  kNetworkError,
};

std::string_view describe(ConnectionCloseReason reason) noexcept;

//
// The flow of events is as follows:
//
// (1) The start() method is called, each subclass is responsible for reading
//     data from the socket.
//
// (2) As soon as the task detects that it has read a complete request,
//     it must create an instance of a sub-class of `GeneralRequest` and
//     `GeneralResponse`. Then it must call `executeRequest(...)` to start the
//     execution of the request.
//
// (3) `executeRequest(...)` will create a handler. A handler is responsible for
//     executing the request. It will take the `request` instance and executes a
//     plan to generate a response. It is possible, that one request generates a
//     response and still does some work afterwards. It is even possible, that a
//     request generates a push stream.
//
//     As soon as a response is available, `sendResponse()` will be called.
//     which must be implemented in the sub-class.
//     It will be called with an response object and an indicator if
//     an error has occurred.
//
//     It is the responsibility of the sub-class to govern what is supported.
//     For example, HTTP will only support one active request executing at a
//     time until the final response has been send out.
//
//     VelocyPack on the other hand, allows multiple active requests. Partial
//     responses are identified by a request id.
//
// (4) Error handling: In case of an error `addErrorResponse()` will be
//     called. This will call `sendResponse()` with an error indicator, which in
//     turn will end the responding request.
//
class CommTask : public std::enable_shared_from_this<CommTask> {
  CommTask(CommTask const&) = delete;
  CommTask const& operator=(CommTask const&) = delete;

 public:
  CommTask(GeneralServer& server, ConnectionInfo info);

  virtual ~CommTask() = default;

  // callable from any thread
  virtual void start() = 0;
  virtual void stop(ConnectionCloseReason reason) = 0;

  void setTimingData(uint64_t id, RequestTimingData&& data);

  static constexpr size_t MaximalBodySize = 1024 * 1024 * 1024;  // 1024 MB

 protected:
  virtual std::unique_ptr<GeneralResponse> createResponse(
      rest::ResponseCode, uint64_t messageId) = 0;

  /// @brief send the response to the client.
  virtual void sendResponse(std::unique_ptr<GeneralResponse>,
                            RequestTimingData) = 0;

  enum class Flow : bool { Continue = true, Abort = false };

  /// Must be called before calling executeRequest, will add an error
  /// response if execution is supposed to be aborted
  Flow prepareExecution(auth::TokenCache::Entry const&, GeneralRequest&,
                        ServerState::Mode mode);

  /// Must be called from sendResponse, before response is rendered
  void finishExecution(GeneralResponse&, std::string const& cors) const;

  /// Push this request into the execution pipeline
  void executeRequest(std::unique_ptr<GeneralRequest> request,
                      std::unique_ptr<GeneralResponse> response,
                      ServerState::Mode mode);

  [[nodiscard]] RequestTimingData& acquireTimingData(uint64_t id);
  [[nodiscard]] RequestTimingData& timingData(uint64_t id);
  [[nodiscard]] RequestTimingData stealTimingData(uint64_t id);
  void finalizeTimingData(RequestTimingData& data);

  /// @brief send response including error response body
  void sendErrorResponse(rest::ResponseCode, rest::ContentType,
                         uint64_t messageId, ErrorCode errorNum,
                         std::string_view errorMessage = {});

  /// @brief send simple response including response body
  void sendSimpleResponse(rest::ResponseCode, rest::ContentType,
                          uint64_t messageId, velocypack::Buffer<uint8_t>&&);

  ////////////////////////////////////////////////////////////////////////////////
  /// @brief checks the access rights for a specified path, includes automatic
  ///        exceptions for /_api/users to allow logins without authorization
  ////////////////////////////////////////////////////////////////////////////////
  Flow canAccessPath(auth::TokenCache::Entry const&, GeneralRequest&) const;

  bool allowCorsCredentials(std::string const& origin) const;

  /// handle an OPTIONS request, will send response
  void processCorsOptions(std::unique_ptr<GeneralRequest> req,
                          std::string const& origin);

  /// check authentication headers
  auth::TokenCache::Entry checkAuthHeader(GeneralRequest& request,
                                          ServerState::Mode mode);

  /// decompress content
  Result handleContentEncoding(GeneralRequest&);

  // HTTP status for a failed handleContentEncoding()
  static rest::ResponseCode contentEncodingErrorCode(
      Result const& res) noexcept;

 private:
  void handleRequestStartup(std::shared_ptr<RestHandler>);
  void handleRequestSync(std::shared_ptr<RestHandler>);
  bool handleRequestAsync(std::shared_ptr<RestHandler>,
                          uint64_t* jobId = nullptr);

  mutable std::mutex _statisticsMutex;
  containers::NodeHashMap<uint64_t, RequestTimingData> _statisticsMap;

 protected:
  GeneralServer& _server;
  GeneralServerFeature& _generalServerFeature;
  ApiRecordingFeature& _apiRecordingFeature;
  // TODO make this a reference
  AuthenticationFeature* _auth;
  DatabaseFeature& _databaseFeature;
  RbacFeature& _rbacFeature;
  ServerSecurityFeature& _securityFeature;
  ConnectionInfo _connectionInfo;

  ConnectionTimeRecorder _connectionStatistics;
  metrics::GaugeCounterGuard<double> _connectionHttp;
  std::chrono::milliseconds _keepAliveTimeout;

  // contains value of "x-arango-source"
  std::string _requestSource;
  // whether or not the request was originated by a user (true)
  // or if it is a cluster-internal request (false).
  // we use this flag to save some reduce verbosity of responses
  // (verbose user-facing HTTP response headers) in
  // cluster-internal-only traffic.
  bool _isUserRequest;
};
}  // namespace rest
}  // namespace arangodb
