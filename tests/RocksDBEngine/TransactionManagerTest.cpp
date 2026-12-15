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

#include "gtest/gtest.h"

#include <chrono>
#include <stop_token>
#include <thread>

#include "ApplicationFeatures/ApplicationServer.h"
#include "Metrics/Counter.h"
#include "RocksDBEngine/StorageEngineDataTest.h"
#include "Transaction/Manager.h"
#include "Transaction/ManagerFeature.h"
#include "Transaction/OperationOrigin.h"

namespace arangodb::tests {

// -----------------------------------------------------------------------------
// --SECTION--                                                        test suite
// -----------------------------------------------------------------------------

/// @brief test RocksDBTransactionManager

/// @brief simple non-overlapping
TEST(RocksDBTransactionManager, test_non_overlapping) {
  application_features::ApplicationServer server{nullptr, nullptr};
  metrics::Counter expiredTransactions{0, "arangodb_transactions_expired_total",
                                       "", ""};
  transaction::Manager tm(server, transaction::ManagerFeatureOptions{},
                          expiredTransactions, std::stop_token{});

  EXPECT_EQ(tm.getActiveTransactionCount(), 0);
  EXPECT_TRUE(tm.holdTransactions(500));
  tm.releaseTransactions();

  auto guard =
      tm.registerTransaction(static_cast<TransactionId>(1), false, false);
  EXPECT_EQ(tm.getActiveTransactionCount(), 1);
  guard.reset();
  EXPECT_EQ(tm.getActiveTransactionCount(), 0);

  EXPECT_TRUE(tm.holdTransactions(500));
  tm.releaseTransactions();
}

/// @brief simple non-overlapping
TEST(RocksDBTransactionManager, test_overlapping) {
  auto trxId = static_cast<TransactionId>(1);
  application_features::ApplicationServer server{nullptr, nullptr};
  metrics::Counter expiredTransactions{0, "arangodb_transactions_expired_total",
                                       "", ""};
  transaction::Manager tm(server, transaction::ManagerFeatureOptions{},
                          expiredTransactions, std::stop_token{});

  std::chrono::milliseconds five(5);

  EXPECT_EQ(tm.getActiveTransactionCount(), 0);
  EXPECT_TRUE(tm.holdTransactions(500));

  auto guard = tm.registerTransaction(trxId, false, false);
  EXPECT_EQ(tm.getActiveTransactionCount(), 1);

  std::atomic<bool> done;

  auto getReadLock = [&]() -> void {
    tm.commitManagedTrx(trxId, "foo").waitAndGet();
    done = true;
  };

  std::thread reader(getReadLock);

  EXPECT_EQ(tm.getActiveTransactionCount(), 1);
  std::this_thread::sleep_for(five);
  EXPECT_FALSE(done);

  tm.releaseTransactions();

  reader.join();

  EXPECT_EQ(tm.getActiveTransactionCount(), 1);
  guard.reset();
  EXPECT_EQ(tm.getActiveTransactionCount(), 0);
}

TEST_F(StorageEngineDataTest, ManagedTransactionIsRefusedDuringSoftShutdown) {
  auto database = makeDatabase("testDatabase", 42);
  std::stop_source softShutdown;
  metrics::Counter expired{0, "arangodb_transactions_expired_total", "", ""};
  transaction::Manager tm(_suite->server, transaction::ManagerFeatureOptions{},
                          expired, softShutdown.get_token());
  softShutdown.request_stop();

  auto res = tm.createManagedTrx(
                   *database, VPackSlice::emptyObjectSlice(),
                   transaction::OperationOriginInternal{"unit test"}, false)
                 .waitAndGet();
  EXPECT_EQ(res.errorNumber(), TRI_ERROR_SHUTTING_DOWN);
}

}  // namespace arangodb::tests
