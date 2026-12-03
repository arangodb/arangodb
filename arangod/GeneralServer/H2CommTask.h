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

#include "GeneralServer/AsioSocket.h"
#include "GeneralServer/GeneralCommTask.h"

#include <boost/lockfree/queue.hpp>
#include <nghttp2/nghttp2.h>
#include <velocypack/Buffer.h>

#include <atomic>
#include <memory>
#include <map>

namespace arangodb {
class HttpRequest;
class HttpResponse;

/// @brief maximum number of concurrent streams
static constexpr uint32_t H2MaxConcurrentStreams = 32;

namespace rest {
struct H2Response;

template<SocketType T>
class H2CommTask final : public GeneralCommTask<T> {
 public:
  H2CommTask(GeneralServer& server, ConnectionInfo,
             std::shared_ptr<AsioSocket<T>> so);
  ~H2CommTask() noexcept;

  void start() override;
  /// @brief upgrade from  H1 connection, must not call start
  void upgradeHttp1(std::unique_ptr<HttpRequest> req);

 protected:
  virtual bool readCallback(asio_ns::error_code ec) override;
  virtual void setIOTimeout() override;

  virtual void sendResponse(std::unique_ptr<GeneralResponse> response,
                            RequestTimingData data) override;

  virtual std::unique_ptr<GeneralResponse> createResponse(
      rest::ResponseCode, uint64_t messageId) override;

 private:
  static int on_begin_headers(nghttp2_session* session,
                              const nghttp2_frame* frame, void* user_data);
  static int on_header(nghttp2_session* session, const nghttp2_frame* frame,
                       const uint8_t* name, size_t namelen,
                       const uint8_t* value, size_t valuelen, uint8_t flags,
                       void* user_data);
  static int on_frame_recv(nghttp2_session* session, const nghttp2_frame* frame,
                           void* user_data);
  static int on_data_chunk_recv(nghttp2_session* session, uint8_t flags,
                                int32_t stream_id, const uint8_t* data,
                                size_t len, void* user_data);
  static int on_stream_close(nghttp2_session* session, int32_t stream_id,
                             uint32_t error_code, void* user_data);
  static int on_frame_send(nghttp2_session* session, const nghttp2_frame* frame,
                           void* user_data);

  static int on_frame_not_send(nghttp2_session* session,
                               const nghttp2_frame* frame, int lib_error_code,
                               void* user_data);

  static int on_invalid_frame_recv(nghttp2_session* session,
                                   const nghttp2_frame* frame,
                                   int lib_error_code, void* user_data);

  static int on_error_callback(nghttp2_session* session, int lib_error_code,
                               const char* msg, size_t len, void* user_data);

  // ongoing Http2 stream
  struct Stream final {
    explicit Stream(std::unique_ptr<HttpRequest> req)
        : request(std::move(req)) {}

    std::string origin;

    std::unique_ptr<HttpRequest> request;
    std::unique_ptr<HttpResponse> response;  // hold response memory
    bool mustSendAuthHeader = true;

    size_t headerBuffSize = 0;  // total header size
    size_t responseOffset = 0;  // current offset in response body
    // bytes this stream has added to the connection budget
    size_t bodySize = 0;
    // stream was reset for an oversized body; must not be dispatched
    bool bodyLimitExceeded = false;
  };

  /// init h2 session
  void initNgHttp2Session();

  /// handle stream request in arangodb
  void processStream(Stream& strm);

  /// returns this stream's body bytes to the budgets; safe to call twice
  void releaseBufferedBody(Stream& strm) noexcept;

  void processRequest(Stream& stream, std::unique_ptr<HttpRequest> req);

  /// should close connection
  bool shouldStop() const;

  // queue the response onto the session, call only on IO thread
  void queueHttp2Responses();

  /// actually perform writing
  void doWrite();

  Stream* createStream(int32_t sid, std::unique_ptr<HttpRequest>);
  Stream* findStream(int32_t sid);

 private:
  /// @brief used to generate the full url for debugging
  std::string url(HttpRequest const* req) const;

  velocypack::Buffer<uint8_t> _outbuffer;

  boost::lockfree::queue<HttpResponse*,
                         boost::lockfree::capacity<H2MaxConcurrentStreams>>
      _responses;

  std::map<int32_t, Stream> _streams;

  // undispatched body bytes across this connection's streams
  size_t _bufferedBodyBytes = 0;

  nghttp2_session* _session = nullptr;

  std::atomic<unsigned> _numProcessing{0};

  std::atomic<bool> _signaledWrite{false};
};
}  // namespace rest
}  // namespace arangodb
