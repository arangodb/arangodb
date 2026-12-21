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
#include <optional>
#include <vector>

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

// when the async task cannot be queued, the callback runs synchronously and
// must still see the state it captured
TEST_F(SharedQueryStateTest,
       async_task_runs_synchronously_when_queues_are_full) {
  scheduler.rejectBoundedItems = true;
  sharedState->setMaxTasks(4);

  std::vector<int> captured{1, 2, 3};
  std::vector<int> seen;
  std::optional<bool> wasAsync;
  bool queued = sharedState->asyncExecuteAndWakeup(
      [captured, &seen, &wasAsync](bool isAsync) {
        seen = captured;
        wasAsync = isAsync;
        return true;
      });

  EXPECT_FALSE(queued);
  ASSERT_TRUE(wasAsync.has_value());
  EXPECT_FALSE(*wasAsync);
  EXPECT_EQ(seen, (std::vector<int>{1, 2, 3}));
  EXPECT_TRUE(scheduler.queueEmpty());
  EXPECT_TRUE(sharedState->noTasksRunning());
}
