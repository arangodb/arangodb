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

#include "RbacFeature.h"

#include "Auth/Rbac/BackendImpl.h"
#include "Auth/Rbac/CacheImpl.h"
#include "Auth/Rbac/NoHashMap.h"
#include "Auth/Rbac/ServiceImpl.h"
#include "Auth/Rbac/ShardedHashMap.h"
#include "GeneralServer/AuthenticationFeature.h"
#include "GeneralServer/GeneralServerFeature.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Metrics/MetricsFeature.h"
#include "Network/NetworkFeature.h"

#include <chrono>

namespace arangodb {

namespace {
/**
 * Converts a startup option given in seconds to a duration of the rbac clock
 */
auto secondsToDuration(double seconds) -> rbac::clock::Duration {
  return std::chrono::duration_cast<rbac::clock::Duration>(
      std::chrono::duration<double>{seconds});
}

/**
 * Creates the hash map for the cache, a lifetime of zero switches caching off
 */
auto makeHashMap(rbac::clock::IClock& clock, double itemLifetimeInSeconds)
    -> std::unique_ptr<rbac::HashMap> {
  if (itemLifetimeInSeconds == 0.0) {
    return std::make_unique<rbac::NoHashMap>();
  }
  return std::make_unique<rbac::ShardedHashMap<16>>(
      clock, rbac::HashMap::Timings::fromLifetime(
                 secondsToDuration(itemLifetimeInSeconds)));
}
}  // namespace

RbacFeature::RbacFeature(application_features::ApplicationServer& server,
                         AuthenticationFeature& authenticationFeature)
    : application_features::ApplicationFeature{server, *this},
      _authenticationFeature(authenticationFeature) {
  setOptional(true);
  startsAfter<NetworkFeature>();
  startsAfter<AuthenticationFeature>();
  startsBefore<GeneralServerFeature>();
}

RbacFeature::~RbacFeature() = default;

void RbacFeature::prepare() {
  if (!rbacEnabled()) {
    LOG_TOPIC("5a0e2", DEBUG, Logger::AUTHORIZATION)
        << "External RBAC service not configured, RBAC is disabled";
    return;
  }

  auto* pool = server().getFeature<NetworkFeature>().pool();
  TRI_ASSERT(pool != nullptr);

  auto& requestDuration = rbac::addRequestDurationMetric(
      server().getFeature<metrics::MetricsFeature>());

  auto endpoint = _authenticationFeature.externalRbacService();
  auto backend = std::make_unique<rbac::BackendImpl>(
      *pool, std::string{endpoint}, &requestDuration);
  auto cache = std::make_unique<rbac::CacheImpl>(
      std::move(backend),
      makeHashMap(_clock, _authenticationFeature.rbacCacheItemLifetime()));
  // TODO start refresh-cycle and gc-cycle
  _service = std::make_unique<rbac::ServiceImpl>(std::move(cache));

  LOG_TOPIC("66f4a", INFO, Logger::AUTHORIZATION)
      << "External RBAC service enabled, endpoint: " << endpoint
      << ", permissions are cached for "
      << _authenticationFeature.rbacCacheItemLifetime()
      << " seconds (0 = not cached)";
}

void RbacFeature::unprepare() { _service.reset(); }

rbac::Service* RbacFeature::service() const noexcept {
  // Assert the state, so there can be no confusion whether the service is
  // nullptr because RBAC is disabled, or whether it just hasn't been created
  // yet.
  // Technically, it's also already available when PREPARED, but there's
  // currently no need to use it before STARTED.
  TRI_ASSERT(state() == State::STARTED);
  TRI_ASSERT((_service != nullptr) == _authenticationFeature.rbacEnabled());
  return _service.get();
}

bool RbacFeature::rbacEnabled() const noexcept {
  return _authenticationFeature.rbacEnabled();
}

}  // namespace arangodb
