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
#include "ClusterEngine/ClusterCollectionSample.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Basics/debugging.h"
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

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace arangodb {
namespace {

auto compareShardNames(std::string const& left, std::string const& right)
    -> bool {
  auto const leftId = ShardID::shardIdFromString(left);
  auto const rightId = ShardID::shardIdFromString(right);
  if (leftId.ok() && rightId.ok()) {
    return leftId.get() < rightId.get();
  }
  return left < right;
}

// Per-shard document counts from a detailed count on a coordinator
// ({"s1001": 17, ...}), in shard id order. Shard id order does not change on
// failover or resync, which keeps samples reproducible.
struct DetailedShardCounts {
  std::vector<std::string> shards;
  std::vector<std::uint64_t> sizes;
};

// Precondition: `countByShard` is an object whose values are non-negative
// integers.
auto makeDetailedShardCounts(velocypack::Slice countByShard)
    -> DetailedShardCounts {
  auto shards = std::vector<std::string>{};
  shards.reserve(countByShard.length());
  for (auto const shard : velocypack::ObjectIterator(countByShard, true)) {
    shards.emplace_back(shard.key.stringView());
  }
  std::ranges::sort(shards, compareShardNames);

  auto sizes = std::vector<std::uint64_t>{};
  sizes.reserve(shards.size());
  for (auto const& shard : shards) {
    sizes.push_back(countByShard.get(shard).getNumber<std::uint64_t>());
  }
  return DetailedShardCounts{.shards = std::move(shards),
                             .sizes = std::move(sizes)};
}

struct ShardRequest {
  std::string shard;
  sampling::ShardSample sample;
};

auto determineShardRequests(DetailedShardCounts const& counts,
                            std::vector<sampling::ShardSample> const& plan)
    -> std::vector<ShardRequest> {
  auto requests = std::vector<ShardRequest>{};
  for (std::size_t shard = 0; shard < plan.size(); ++shard) {
    if (plan[shard].count > 0) {
      requests.push_back(
          ShardRequest{.shard = counts.shards[shard], .sample = plan[shard]});
    }
  }
  return requests;
}

auto sendShardRequest(network::ConnectionPool* pool,
                      network::RequestOptions const& options,
                      CollectionSampleFormat format,
                      ShardRequest const& request) -> network::FutureRes {
  auto body =
      buildShardSampleBody(format, request.sample.count, request.sample.seed);
  return network::sendRequestRetry(
      pool, absl::StrCat("shard:", request.shard), fuerte::RestVerb::Post,
      absl::StrCat("/_api/collection/", request.shard, "/sample"),
      std::move(*body.steal()), options);
}

auto toClientError(Result const& shardError, std::string_view shard) -> Result {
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

auto calcEntryCount(std::vector<velocypack::Slice> const& shardEntries)
    -> std::uint64_t {
  auto count = std::uint64_t{0};
  for (auto const entries : shardEntries) {
    count += entries.length();
  }
  return count;
}

// The merged array copies the entries of all shards. A shuffle also needs one
// Slice per entry.
auto calcMergeMemory(std::vector<velocypack::Slice> const& shardEntries,
                     bool shuffle) -> std::uint64_t {
  auto bytes = std::uint64_t{0};
  for (auto const entries : shardEntries) {
    bytes += entries.byteSize();
  }
  if (shuffle) {
    bytes += calcEntryCount(shardEntries) * sizeof(velocypack::Slice);
  }
  return bytes;
}

// The responses come in shard order. The shuffle mixes the shards, so that
// every prefix of the result is a uniform sample.
auto shuffleEntries(sampling::SampleGenerator& rng,
                    std::vector<velocypack::Slice> const& shardEntries)
    -> std::vector<velocypack::Slice> {
  auto entries = std::vector<velocypack::Slice>{};
  entries.reserve(calcEntryCount(shardEntries));
  for (auto const shard : shardEntries) {
    for (auto const entry : velocypack::ArrayIterator(shard)) {
      entries.push_back(entry);
    }
  }
  sampling::shuffle(rng, std::span{entries});
  return entries;
}

auto buildArray(std::vector<velocypack::Slice> const& entries)
    -> velocypack::Builder {
  auto array = velocypack::Builder{};
  array.openArray(true);
  for (auto const entry : entries) {
    array.add(entry);
  }
  array.close();
  return array;
}

auto concatenateArrays(std::vector<velocypack::Slice> const& arrays)
    -> velocypack::Builder {
  auto array = velocypack::Builder{};
  array.openArray(true);
  for (auto const part : arrays) {
    for (auto const entry : velocypack::ArrayIterator(part)) {
      array.add(entry);
    }
  }
  array.close();
  return array;
}

auto collectShardEntries(
    std::vector<ShardRequest> const& requests,
    std::vector<futures::Try<network::Response>>& responses,
    sampling::SampleGenerator& rng, bool shuffle,
    CollectionSampleMemory& memory) -> ResultT<CollectionSample> {
  auto responseMemory = CollectionSampleMemoryScope{memory};
  responseMemory.increase(calcReceivedBytes(responses));
  auto shardEntries = std::vector<velocypack::Slice>{};
  shardEntries.reserve(requests.size());
  for (std::size_t i = 0; i < requests.size(); ++i) {
    auto const& response = responses[i].get();
    if (auto const result = response.combinedResult(); result.fail()) {
      return toClientError(result, requests[i].shard);
    }
    auto entries = getShardEntries(response);
    if (entries.fail()) {
      return toClientError(entries.result(), requests[i].shard);
    }
    shardEntries.push_back(*entries);
  }

  auto mergeMemory = CollectionSampleMemoryScope{memory};
  mergeMemory.increase(calcMergeMemory(shardEntries, shuffle));
  auto const merged = shuffle ? buildArray(shuffleEntries(rng, shardEntries))
                              : concatenateArrays(shardEntries);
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

  auto const counts = makeDetailedShardCounts(countResult.slice());
  auto rng = sampling::SampleGenerator{options.seed};
  auto const plan =
      sampling::planShardSamples(rng, options.count, counts.sizes);
  auto const requests = determineShardRequests(counts, plan);

  auto* pool =
      collection.vocbase().server().getFeature<NetworkFeature>().pool();
  auto requestOptions = network::RequestOptions{};
  requestOptions.database = collection.vocbase().name();
  requestOptions.retryNotFound = true;

  auto futures = std::vector<network::FutureRes>{};
  futures.reserve(requests.size());
  for (auto const& request : requests) {
    futures.push_back(
        sendShardRequest(pool, requestOptions, options.format, request));
  }
  auto responses = co_await futures::collectAll(std::move(futures));
  co_return collectShardEntries(requests, responses, rng, options.shuffle,
                                memory);
}

}  // namespace arangodb
