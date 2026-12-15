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

#include <gtest/gtest.h>

#include <memory>

#include "Aql/SharedQueryState.h"
#include "Mocks/FakeScheduler.h"
#include "Mocks/Servers.h"

using namespace arangodb;
using namespace arangodb::aql;
using namespace arangodb::tests;

struct SharedQueryStateTest : ::testing::Test {
  SharedQueryStateTest()
      : scheduler(mockApplicationServer.server()),
        sharedState(std::make_shared<SharedQueryState>(
            mockApplicationServer.server(), &scheduler)) {}

  mocks::MockRestServer mockApplicationServer;
  FakeScheduler scheduler;
  std::shared_ptr<SharedQueryState> sharedState;
};

TEST_F(SharedQueryStateTest, wakeup_reaches_handler) {
  int wakeups = 0;
  sharedState->setWakeupHandler([&]() {
    ++wakeups;
    return true;
  });

  sharedState->executeAndWakeup([]() { return true; });

  ASSERT_EQ(scheduler.queueSize(), 1u);
  scheduler.runOnce();
  EXPECT_EQ(wakeups, 1);
  EXPECT_TRUE(scheduler.queueEmpty());
}

// a suspended RestHandler is only resumed by its wakeup handler, so a full
// scheduler queue must not swallow the wakeup (BTS-2643)
TEST_F(SharedQueryStateTest, wakeup_is_not_dropped_when_queues_are_full) {
  scheduler.rejectBoundedItems = true;

  int wakeups = 0;
  sharedState->setWakeupHandler([&]() {
    ++wakeups;
    return true;
  });

  sharedState->executeAndWakeup([]() { return true; });

  ASSERT_EQ(scheduler.queueSize(), 1u);
  scheduler.runOnce();
  EXPECT_EQ(wakeups, 1);

  // the shared state must still be usable for further wakeups
  sharedState->executeAndWakeup([]() { return true; });
  ASSERT_EQ(scheduler.queueSize(), 1u);
  scheduler.runOnce();
  EXPECT_EQ(wakeups, 2);
}
