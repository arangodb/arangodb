////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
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

#include "GeneralServer/Acceptor.h"
#include "GeneralServer/GeneralServer.h"
#include "GeneralServer/GeneralServerFeature.h"
#include "Logger/Logger.h"
#include "Metrics/MetricsFeature.h"
#include "Mocks/LogLevels.h"
#include "Mocks/Servers.h"

#include <gtest/gtest.h>

using namespace arangodb;
using namespace arangodb::rest;

namespace {

// Counts retries instead of starting a real async_accept, so that the
// decision in Acceptor::handleError can be observed.
class FakeAcceptor final : public Acceptor {
 public:
  FakeAcceptor(GeneralServer& server, IoContext& ctx)
      : Acceptor(server, ctx, nullptr) {}

  void open() override { _open = true; }
  void close() override { _open = false; }
  void cancel() override {}
  void asyncAccept() override { ++asyncAcceptCalls; }

  using Acceptor::handleError;

  int asyncAcceptCalls = 0;
};

}  // namespace

class AcceptorTest
    : public ::testing::Test,
      public tests::LogSuppressor<Logger::COMMUNICATION, LogLevel::ERR> {
 protected:
  tests::mocks::MockMetricsServer mockServer;
  GeneralServerFeature& feature =
      mockServer.addFeatureUntracked<GeneralServerFeature>(
          mockServer.getFeature<metrics::MetricsFeature>());
  GeneralServer generalServer{feature, 1, false};
  FakeAcceptor acceptor{generalServer, generalServer.selectIoContext()};
};

// Behaviour before the change:
// operation_aborted had a special handling after acceptor was closed, so it was
// not retrying, this behaviour should stay the same.
TEST_F(AcceptorTest, closed_acceptor_does_not_retry_after_operation_aborted) {
  acceptor.open();
  acceptor.close();
  acceptor.handleError(asio_ns::error::operation_aborted);
  EXPECT_EQ(0, acceptor.asyncAcceptCalls);
}

// With the fix that makes close and cancel properly async, we can run into:
// A connection was accepted and is successful and its completion handler
// is queued and creates an order like this on the queue:
// [close, conHandler]
// close now runs, nothing to cancel/abort as the connection is already accepted
// and the handler is queued.
// Now the acceptor is closed and the conHandler is called, which will
// again lead to asyncAccept on a closed socket, which leads to bad_descriptor.
// This test cannot really reproduce this, but the mistake was in the retrying
// `handleError`, which should now not retry after close anymore on any error.
TEST_F(AcceptorTest, closed_acceptor_does_not_retry_after_bad_descriptor) {
  acceptor.open();
  acceptor.close();
  acceptor.handleError(asio_ns::error::bad_descriptor);
  EXPECT_EQ(0, acceptor.asyncAcceptCalls);
}

// reloadTLS does lead to operation_aborted, so we want it to retry
TEST_F(AcceptorTest, open_acceptor_retries_after_cancel) {
  acceptor.open();
  acceptor.handleError(asio_ns::error::operation_aborted);
  EXPECT_EQ(1, acceptor.asyncAcceptCalls);
}

TEST_F(AcceptorTest, open_acceptor_retries_after_transient_error) {
  acceptor.open();
  acceptor.handleError(asio_ns::error::no_descriptors);
  EXPECT_EQ(1, acceptor.asyncAcceptCalls);
}
