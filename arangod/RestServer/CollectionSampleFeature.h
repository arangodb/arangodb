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
#include "Metrics/Fwd.h"
#include "RestServer/CollectionSampleFeatureOptions.h"
#include "VocBase/CollectionSampleMemory.h"

#include <chrono>
#include <cstdint>

namespace arangodb {

struct CollectionSampleMetricsRecord;

class CollectionSampleFeature final
    : public application_features::ApplicationFeature {
 public:
  static constexpr std::string_view name() noexcept {
    return "CollectionSample";
  }

  CollectionSampleFeature(application_features::ApplicationServer& server,
                          metrics::IRegistry& metricsRegistry,
                          CollectionSampleFeatureOptions options);

  auto options() const noexcept -> CollectionSampleFeatureOptions const& {
    return _options;
  }

  auto memoryBudget() noexcept -> CollectionSampleMemoryBudget& {
    return _memoryBudget;
  }

  // Called once per sample request that this server answered, also for the
  // shard requests that a DB server answers for a coordinator.
  auto recordSample(std::uint64_t requestedCount,
                    CollectionSampleMetricsRecord const& metrics,
                    std::chrono::duration<double> duration) -> void;

 private:
  CollectionSampleFeatureOptions _options;
  metrics::Histogram<metrics::LogScale<std::uint64_t>>& _requestedCount;
  metrics::Counter& _scannedEntries;
  metrics::Histogram<metrics::LogScale<double>>& _duration;
  CollectionSampleMemoryBudget _memoryBudget;
};

}  // namespace arangodb
