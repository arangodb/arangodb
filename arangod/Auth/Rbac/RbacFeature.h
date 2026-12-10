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

#pragma once

#include "ApplicationFeatures/ApplicationFeature.h"
#include "Async/async.h"
#include "Auth/Rbac/Cache/Clock.h"
#include "Scheduler/Scheduler.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace arangodb::rbac {
struct Cache;
struct Service;
}  // namespace arangodb::rbac

namespace arangodb {
class AuthenticationFeature;

class RbacFeature final : public application_features::ApplicationFeature {
 public:
  static constexpr auto name() noexcept -> std::string_view { return "Rbac"; }

  explicit RbacFeature(application_features::ApplicationServer& server,
                       AuthenticationFeature& authenticationFeature);
  ~RbacFeature() override;

  void prepare() override;
  void start() override;
  void beginShutdown() override;
  void stop() override;
  void unprepare() override;

  /// @brief returns the rbac::Service, or nullptr if RBAC is not enabled
  [[nodiscard]] auto service() const noexcept -> rbac::Service*;

  [[nodiscard]] bool rbacEnabled() const noexcept;

 private:
  AuthenticationFeature& _authenticationFeature;
  rbac::clock::SteadyClock _clock;  // has to outlive _service
  std::unique_ptr<rbac::Service> _service;

  /// @brief queues the next refresh and garbage collection of the cache on
  /// the scheduler, does nothing when cache maintenance is stopped
  void queueCacheMaintenance();
  /// @brief refreshes and garbage collects the cache once without blocking,
  /// queues the next cache maintenance when it is finished
  auto maintainCache() -> async<void>;

  // cache inside of _service, nullptr if RBAC or its cache is switched off
  rbac::Cache* _cache = nullptr;
  rbac::clock::Duration _cacheMaintenanceInterval{};
  // protects the cache maintenance members below
  std::mutex _cacheMaintenanceMutex;
  // makes sure to be able to cancel delayed item before it is scheduled
  Scheduler::WorkHandle _cacheMaintenanceItem;
  // makes sure a running maintenance item finishes before cache is destroyed
  std::condition_variable _cacheMaintenanceFinished;
  bool _cacheMaintenanceRunning = false;
  // makes sure that maintenance item is not created or starts running when
  // server is stopping
  bool _cacheMaintenanceStopped = false;
};

}  // namespace arangodb
