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
#include "RestServer/CollectionSampleFeature.h"

#include "ApplicationFeatures/GreetingsFeaturePhase.h"
#include "Metrics/CounterBuilder.h"
#include "Metrics/GaugeBuilder.h"
#include "Metrics/HistogramBuilder.h"
#include "Metrics/IRegistry.h"
#include "Metrics/LogScale.h"
#include "VocBase/CollectionSample.h"

namespace arangodb {
namespace {

struct RequestedCountScale {
  static auto scale() -> metrics::LogScale<std::uint64_t> {
    return {10, 0, 1'000'000, 7};
  }
};

struct DurationScale {
  static auto scale() -> metrics::LogScale<double> {
    return {10.0, 0.0, 1000.0, 8};
  }
};

}  // namespace

DECLARE_HISTOGRAM(arangodb_collection_sample_requested_count,
                  RequestedCountScale,
                  "Requested count of collection sample requests");
DECLARE_COUNTER(arangodb_collection_sample_scanned_entries_total,
                "Primary index entries read by collection sample requests");
DECLARE_HISTOGRAM(arangodb_collection_sample_duration, DurationScale,
                  "Duration of collection sample requests [s]");
DECLARE_GAUGE(arangodb_collection_sample_memory_usage, std::uint64_t,
              "Memory reserved by collection sample requests [bytes]");
DECLARE_COUNTER(arangodb_collection_sample_memory_limit_reached_total,
                "Number of times the collection sample memory limit was "
                "reached");

CollectionSampleFeature::CollectionSampleFeature(
    application_features::ApplicationServer& server,
    metrics::IRegistry& metricsRegistry, CollectionSampleFeatureOptions options)
    : ApplicationFeature{server, *this},
      _options(options),
      _requestedCount(
          metricsRegistry.add(arangodb_collection_sample_requested_count{})),
      _scannedEntries(metricsRegistry.add(
          arangodb_collection_sample_scanned_entries_total{})),
      _duration(metricsRegistry.add(arangodb_collection_sample_duration{})),
      _memoryBudget(
          _options.maxMemoryUsage,
          metricsRegistry.add(arangodb_collection_sample_memory_usage{}),
          metricsRegistry.add(
              arangodb_collection_sample_memory_limit_reached_total{})) {
  setOptional(false);
  startsAfter<application_features::GreetingsFeaturePhase>();
}

auto CollectionSampleFeature::recordSample(
    std::uint64_t requestedCount, CollectionSampleMetricsRecord const& metrics,
    std::chrono::duration<double> duration) -> void {
  _requestedCount.count(requestedCount);
  _scannedEntries.count(metrics.scannedEntries);
  _duration.count(duration.count());
}

}  // namespace arangodb
