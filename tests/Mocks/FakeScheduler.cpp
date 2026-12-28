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

#include "FakeScheduler.h"

#include <gtest/gtest.h>

#include "Basics/SourceLocation.h"
#include "Logger/LogMacros.h"

namespace arangodb {
namespace tests {

bool FakeScheduler::queueItem(RequestLane lane,
                              std::unique_ptr<WorkItemBase> item,
                              bool bounded) {
  if (bounded && rejectBoundedItems) {
    return false;
  }
  _queue.emplace_back(std::move(item));
  return true;
}

void FakeScheduler::toVelocyPack(velocypack::Builder& builder) const {
  ADB_PROD_ASSERT(false) << "not implemented";
}

Scheduler::QueueStatistics FakeScheduler::queueStatistics() const {
  ADB_PROD_ASSERT(false) << "not implemented";
  return QueueStatistics();
}

void FakeScheduler::trackCreateHandlerTask() noexcept {
  ADB_PROD_ASSERT(false) << "not implemented";
}
void FakeScheduler::trackBeginOngoingLowPriorityTask() noexcept {
  ADB_PROD_ASSERT(false) << "not implemented";
}
void FakeScheduler::trackEndOngoingLowPriorityTask() noexcept {
  ADB_PROD_ASSERT(false) << "not implemented";
}

void FakeScheduler::trackQueueTimeViolation() {
  ADB_PROD_ASSERT(false) << "not implemented";
}
void FakeScheduler::trackQueueItemSize(std::int64_t) noexcept {
  ADB_PROD_ASSERT(false) << "not implemented";
}

uint64_t FakeScheduler::getLastLowPriorityDequeueTime() const noexcept {
  ADB_PROD_ASSERT(false) << "not implemented";
  return 0;
}

/// @brief set the time it took for the last low prio item to be dequeued
/// (time between queuing and dequeing) [ms]
void FakeScheduler::setLastLowPriorityDequeueTime(uint64_t time) noexcept {
  ADB_PROD_ASSERT(false) << "not implemented";
}

/// @brief get information about low prio queue:
std::pair<uint64_t, uint64_t> FakeScheduler::getNumberLowPrioOngoingAndQueued()
    const {
  ADB_PROD_ASSERT(false) << "not implemented";
  return {};
}

double FakeScheduler::approximateQueueFillGrade() const {
  ADB_PROD_ASSERT(false) << "not implemented";
  return 0;
}

double FakeScheduler::unavailabilityQueueFillGrade() const {
  ADB_PROD_ASSERT(false) << "not implemented";
  return 0;
}

bool FakeScheduler::isStopping() {
  ADB_PROD_ASSERT(false) << "not implemented";
  return false;
}

FakeScheduler::FakeScheduler(application_features::ApplicationServer& server)
    : Scheduler(server) {}

FakeScheduler::~FakeScheduler() { ADB_PROD_ASSERT(queueEmpty()); }

bool FakeScheduler::queueEmpty() { return _queue.empty(); }

std::size_t FakeScheduler::queueSize() { return _queue.size(); }

void FakeScheduler::runOnce() {
  TRI_ASSERT(!queueEmpty());
  runOne(0);
}

void FakeScheduler::runOne(std::size_t idx) {
  TRI_ASSERT(idx < _queue.size());
  auto it = _queue.begin();
  std::advance(it, idx);
  auto item = std::move(*it);
  _queue.erase(it);
  item->invoke();
}

}  // namespace tests
}  // namespace arangodb
