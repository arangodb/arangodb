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
#include "Cluster/ClusterCollectionSample.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Basics/Exceptions.h"
#include "Basics/debugging.h"
#include "Cluster/ClusterTrxMethods.h"
#include "Cluster/Utils/ShardID.h"
#include "Futures/Utilities.h"
#include "Logger/LogMacros.h"
#include "Network/Methods.h"
#include "Network/NetworkFeature.h"
#include "RestHandler/CollectionSampleRequest.h"
#include "Sampling/Sampling.h"
#include "Transaction/CountCache.h"
#include "Transaction/Methods.h"
#include "Utils/OperationOptions.h"
#include "Utils/OperationResult.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/vocbase.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Iterator.h>
#include <velocypack/Value.h>

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace arangodb {
namespace {

// Document counts per shard, in shard id order. Shard id order does not change
// on failover or resync, which keeps samples reproducible.
struct DetailedShardCounts {
  std::vector<ShardID> shards;
  std::vector<std::uint64_t> sizes;
};

auto determineShardCounts(transaction::Methods& trx,
                          LogicalCollection const& collection)
    -> async<ResultT<DetailedShardCounts>> {
  auto countResult = co_await trx.countAsync(
      collection.name(), transaction::CountType::kDetailed, OperationOptions{});
  TRI_IF_FAILURE("CollectionSample::countFails") {
    countResult = OperationResult{
        Result{TRI_ERROR_CLUSTER_BACKEND_UNAVAILABLE,
               "simulated count failure for shard s1 on server PRMR-x"},
        OperationOptions{}};
  }
  if (countResult.fail()) {
    LOG_TOPIC("0be15", INFO, Logger::CLUSTER)
        << "counting the documents of collection " << collection.name()
        << " for a sample failed: " << countResult.result;
    co_return Result{
        countResult.result.errorNumber(),
        absl::StrCat("could not count the documents of the collection: ",
                     TRI_errno_string(countResult.result.errorNumber()))};
  }

  auto counts = DetailedShardCounts{};
  for (auto const [shard, size] :
       velocypack::ObjectIterator(countResult.slice(), true)) {
    counts.shards.emplace_back(shard.stringView());
    counts.sizes.push_back(size.getNumber<std::uint64_t>());
  }
  std::ranges::sort(std::views::zip(counts.shards, counts.sizes));
  co_return counts;
}

auto buildTransactionHeaders(transaction::Methods const& trx,
                             ShardMap const& shardMap, ShardID const& shard)
    -> network::Headers {
  auto headers = network::Headers{};
  if (!ClusterTrxMethods::isElCheapo(trx)) {
    return headers;
  }
  auto const servers = shardMap.find(shard);
  if (servers == shardMap.end() || servers->second.empty()) {
    THROW_ARANGO_EXCEPTION(TRI_ERROR_CLUSTER_BACKEND_UNAVAILABLE);
  }
  ClusterTrxMethods::addTransactionHeader(trx, servers->second.front(),
                                          headers);
  return headers;
}

struct ShardSample {
  ShardID shard;
  std::uint64_t count;
  std::uint64_t seed;
};

// Splits the count over the shards by their sizes. Every shard samples its
// share with its own seed.
auto planReservoirSamples(sampling::SampleGenerator& rng, std::uint64_t count,
                          DetailedShardCounts const& counts)
    -> std::vector<ShardSample> {
  auto const shardCounts = sampling::splitSampleCount(rng, count, counts.sizes);
  auto samples = std::vector<ShardSample>{};
  for (std::size_t i = 0; i < shardCounts.size(); ++i) {
    // Empty shards draw a seed too, so that the seed of a shard does not
    // depend on which other shards are empty.
    auto const seed = rng();
    if (shardCounts[i] > 0) {
      samples.push_back({counts.shards[i], shardCounts[i], seed});
    }
  }
  return samples;
}

// The union of the bottom-k samples of the shards contains the bottom-k
// sample of the collection, so every shard samples the full count with the
// same seed. The count only serves to skip empty shards.
auto planBottomKSamples(std::uint64_t seed, std::uint64_t count,
                        DetailedShardCounts const& counts)
    -> std::vector<ShardSample> {
  auto samples = std::vector<ShardSample>{};
  if (count == 0) {
    return samples;
  }
  for (std::size_t i = 0; i < counts.shards.size(); ++i) {
    if (counts.sizes[i] > 0) {
      samples.push_back({counts.shards[i], count, seed});
    }
  }
  return samples;
}

auto planShardSamples(sampling::SampleGenerator& rng,
                      CollectionSampleOptions const& options,
                      DetailedShardCounts const& counts)
    -> std::vector<ShardSample> {
  switch (options.method) {
    case CollectionSampleMethod::kBottomK:
      return planBottomKSamples(options.seed, options.count, counts);
    case CollectionSampleMethod::kReservoir:
      return planReservoirSamples(rng, options.count, counts);
  }
  ADB_UNREACHABLE;
}

auto sendShardRequest(network::ConnectionPool* pool,
                      network::RequestOptions const& options,
                      network::Headers headers,
                      CollectionSampleOptions const& sampleOptions,
                      ShardSample const& sample) -> network::FutureRes {
  auto body = buildShardSampleBody(sampleOptions, sample.count, sample.seed);
  auto const name = std::string{sample.shard};
  return network::sendRequestRetry(
      pool, absl::StrCat("shard:", name), fuerte::RestVerb::Post,
      absl::StrCat("/_api/collection/", name, "/sample"),
      std::move(*body.steal()), options, std::move(headers));
}

auto toClientError(Result const& shardError, ShardID shard) -> Result {
  LOG_TOPIC("4c1e7", INFO, Logger::CLUSTER)
      << "collection sample request for shard " << shard
      << " failed: " << shardError;
  if (shardError.is(TRI_ERROR_RESOURCE_LIMIT)) {
    return Result{TRI_ERROR_RESOURCE_LIMIT,
                  "not enough memory for collection samples on a DB-Server; "
                  "retry later or use a smaller count"};
  }
  return Result{shardError.errorNumber(),
                absl::StrCat("a DB-Server could not sample its documents: ",
                             TRI_errno_string(shardError.errorNumber()))};
}

auto getShardEntries(network::Response const& response)
    -> ResultT<velocypack::Slice> {
  auto const body = response.slice();
  auto const entries =
      body.isObject() ? body.get("result") : velocypack::Slice{};
  if (!entries.isArray()) {
    return Result{TRI_ERROR_INTERNAL,
                  "the sample response has no 'result' array"};
  }
  return entries;
}

auto calcReceivedBytes(
    std::vector<futures::Try<network::Response>> const& responses)
    -> std::uint64_t {
  auto bytes = std::uint64_t{0};
  for (auto const& response : responses) {
    if (response.hasValue()) {
      bytes += response.get().payloadSize();
    }
  }
  return bytes;
}

template<std::ranges::input_range Entries>
auto buildArray(Entries&& entries) -> velocypack::Builder {
  auto array = velocypack::Builder{};
  array.openArray(true);
  for (auto const& entry : entries) {
    array.add(entry);
  }
  array.close();
  return array;
}

// The responses come in shard order. The shuffle mixes the shards, so that
// every prefix of the result is a uniform sample.
auto buildShuffledArray(std::vector<velocypack::Slice>& entries,
                        sampling::SampleGenerator& rng, bool shuffle)
    -> velocypack::Builder {
  if (shuffle) {
    sampling::shuffle(rng, std::span{entries});
  }
  return buildArray(entries);
}

// Every shard returned its own bottom-k sample. The `count` keys with the
// lowest ranks among them are the bottom-k sample of the collection.
auto buildLowestRankArray(std::vector<velocypack::Slice> const& entries,
                          std::uint64_t seed, std::uint64_t count,
                          CollectionSampleMemoryScope& memory)
    -> velocypack::Builder {
  using Entry = sampling::RankedKey<std::string_view>;
  memory.increase(entries.size() * sizeof(Entry));
  auto ranked = std::vector<Entry>{};
  ranked.reserve(entries.size());
  for (auto const entry : entries) {
    auto const key = entry.stringView();
    ranked.push_back({calcCollectionSampleRank(seed, key), key});
  }
  auto const selected = std::min<std::size_t>(count, ranked.size());
  std::ranges::partial_sort(ranked, ranked.begin() + selected);
  return buildArray(std::span{ranked}.first(selected) |
                    std::views::transform([](Entry const& entry) {
                      return velocypack::Value(entry.key);
                    }));
}

// `maxEntries` is the number of entries all shards were asked for together. A
// shard returns fewer if documents were removed after the count.
auto mergeShardSamples(std::vector<ShardSample> const& samples,
                       std::vector<futures::Try<network::Response>>& responses,
                       std::uint64_t maxEntries, sampling::SampleGenerator& rng,
                       CollectionSampleOptions const& options,
                       CollectionSampleMemory& memory)
    -> ResultT<CollectionSample> {
  auto responseMemory = CollectionSampleMemoryScope{memory};
  responseMemory.increase(calcReceivedBytes(responses));
  auto mergeMemory = CollectionSampleMemoryScope{memory};
  mergeMemory.increase(maxEntries * sizeof(velocypack::Slice));

  auto entries = std::vector<velocypack::Slice>{};
  entries.reserve(maxEntries);
  auto entryBytes = std::uint64_t{0};
  for (std::size_t i = 0; i < samples.size(); ++i) {
    auto const& response = responses[i].get();
    if (auto const result = response.combinedResult(); result.fail()) {
      return toClientError(result, samples[i].shard);
    }
    auto shardEntries = getShardEntries(response);
    if (shardEntries.fail()) {
      return toClientError(shardEntries.result(), samples[i].shard);
    }
    entryBytes += shardEntries->byteSize();
    for (auto const entry : velocypack::ArrayIterator(*shardEntries)) {
      entries.push_back(entry);
    }
  }

  mergeMemory.increase(entryBytes);
  auto const merged = [&] {
    switch (options.method) {
      case CollectionSampleMethod::kBottomK:
        return buildLowestRankArray(entries, options.seed, options.count,
                                    mergeMemory);
      case CollectionSampleMethod::kReservoir:
        return buildShuffledArray(entries, rng, options.shuffle.value_or(true));
    }
    ADB_UNREACHABLE;
  }();
  // The returned copy stays tracked until the request ends.
  memory.increase(merged.size());
  return CollectionSample{.entries = VPackString{merged.slice()}};
}

}  // namespace

auto sampleOnCoordinator(transaction::Methods& trx,
                         LogicalCollection const& collection,
                         CollectionSampleOptions const& options,
                         CollectionSampleMemory& memory)
    -> async<ResultT<CollectionSample>> {
  auto const counts = co_await determineShardCounts(trx, collection);
  if (counts.fail()) {
    co_return counts.result();
  }
  auto rng = sampling::SampleGenerator{options.seed};
  auto const samples = planShardSamples(rng, options, *counts);

  auto* pool =
      collection.vocbase().server().getFeature<NetworkFeature>().pool();
  auto requestOptions = network::RequestOptions{};
  requestOptions.database = collection.vocbase().name();
  requestOptions.retryNotFound = true;
  auto const shardMap = collection.shardIds();

  auto requestedEntries = std::uint64_t{0};
  auto futures = std::vector<network::FutureRes>{};
  for (auto const& sample : samples) {
    requestedEntries += sample.count;
    futures.push_back(
        sendShardRequest(pool, requestOptions,
                         buildTransactionHeaders(trx, *shardMap, sample.shard),
                         options, sample));
  }
  auto responses = co_await futures::collectAll(std::move(futures));
  co_return mergeShardSamples(samples, responses, requestedEntries, rng,
                              options, memory);
}

}  // namespace arangodb
