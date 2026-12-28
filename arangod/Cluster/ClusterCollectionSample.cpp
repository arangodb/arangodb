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
#include "Cluster/ClusterFeature.h"
#include "Cluster/ClusterInfo.h"
#include "Cluster/ClusterTrxMethods.h"
#include "Cluster/Utils/ShardID.h"
#include "Futures/Utilities.h"
#include "Logger/LogMacros.h"
#include "Network/Methods.h"
#include "Network/NetworkFeature.h"
#include "VocBase/CollectionSample.h"
#include "VocBase/CollectionSampleOptions.h"
#include "Sampling/Sampling.h"
#include "StorageEngine/TransactionState.h"
#include "Transaction/Hints.h"
#include "Transaction/Methods.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/vocbase.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Iterator.h>
#include <velocypack/Value.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace arangodb {

template<>
struct sampling::SampleCursorTraits<velocypack::ArrayIterator> {
  using value_type = std::string_view;

  static auto hasEntry(velocypack::ArrayIterator const& entries) -> bool {
    return entries.valid();
  }
  static auto current(velocypack::ArrayIterator const& entries)
      -> std::string_view {
    return (*entries).stringView();
  }
  static auto next(velocypack::ArrayIterator& entries) -> void {
    entries.next();
  }
};

namespace {

// A smart edge collection stores an edge in more than one of its real
// collections. Reading only the ones of realNamesForRead() sees every edge
// once.
auto determineShardsToRead(LogicalCollection const& collection) -> ShardMap {
  auto& clusterInfo =
      collection.vocbase().server().getFeature<ClusterFeature>().clusterInfo();
  auto shards = ShardMap{};
  for (auto const& name : collection.realNamesForRead()) {
    auto const real =
        clusterInfo.getCollection(collection.vocbase().name(), name);
    auto const realShards = real->shardIds();
    shards.insert(realShards->begin(), realShards->end());
  }
  return shards;
}

auto determineUnknownLeaders(TransactionState const& state,
                             ShardMap const& shards)
    -> ClusterTrxMethods::SortedServersSet {
  auto leaders = ClusterTrxMethods::SortedServersSet{};
  for (auto const& [shard, servers] : shards) {
    if (!servers.empty() && !state.knowsServer(servers.front())) {
      leaders.emplace(servers.front());
    }
  }
  return leaders;
}

// Only the first request to a DB-Server carries the "begin" header of a
// managed transaction. The shard requests run in parallel, so a later request
// to the same leader can arrive first and fail with "transaction not found".
// Starting the transaction on all leaders before the shard requests avoids
// this race.
auto beginTransactionOnLeaders(transaction::Methods& trx,
                               ShardMap const& shards) -> async<Result> {
  if (!trx.state()->hasHint(transaction::Hints::Hint::GLOBAL_MANAGED)) {
    co_return Result{};
  }
  co_return co_await ClusterTrxMethods::beginTransactionOnLeaders(
      trx.stateShrdPtr(), determineUnknownLeaders(*trx.state(), shards),
      transaction::MethodsApi::Asynchronous);
}

auto buildTransactionHeaders(transaction::Methods const& trx,
                             std::vector<ServerID> const& servers)
    -> network::Headers {
  auto headers = network::Headers{};
  if (!ClusterTrxMethods::isElCheapo(trx)) {
    return headers;
  }
  if (servers.empty()) {
    THROW_ARANGO_EXCEPTION(TRI_ERROR_CLUSTER_BACKEND_UNAVAILABLE);
  }
  ClusterTrxMethods::addTransactionHeader(trx, servers.front(), headers);
  return headers;
}

auto sendShardRequest(network::ConnectionPool* pool,
                      network::RequestOptions const& options,
                      network::Headers headers,
                      velocypack::Buffer<std::uint8_t> body,
                      ShardID const& shard) -> network::FutureRes {
  auto const name = std::string{shard};
  return network::sendRequest(
      pool, absl::StrCat("shard:", name), fuerte::RestVerb::Post,
      absl::StrCat("/_api/collection/", name, "/sample"), std::move(body),
      options, std::move(headers));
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

auto mergeLowestRanks(std::span<velocypack::Slice const> shardEntries,
                      std::uint64_t seed, std::uint64_t count)
    -> velocypack::Builder {
  auto cursors = std::vector<velocypack::ArrayIterator>{};
  cursors.reserve(shardEntries.size());
  for (auto const entries : shardEntries) {
    cursors.emplace_back(entries);
  }
  auto array = velocypack::Builder{};
  array.openArray(true);
  sampling::mergeBottomK(
      std::span{cursors},
      [seed](std::string_view key) {
        return calcCollectionSampleRank(seed, key);
      },
      count,
      [&array](std::string_view key) { array.add(velocypack::Value(key)); });
  array.close();
  return array;
}

auto mergeShardSamples(std::vector<ShardID> const& shards,
                       std::vector<futures::Try<network::Response>>& responses,
                       CollectionSampleOptions const& options,
                       CollectionSampleMemory& memory) -> ResultT<VPackString> {
  auto responseMemory = CollectionSampleMemoryScope{memory};
  responseMemory.increase(calcReceivedBytes(responses));
  auto mergeMemory = CollectionSampleMemoryScope{memory};

  auto shardEntries = std::vector<velocypack::Slice>{};
  shardEntries.reserve(shards.size());
  auto entryBytes = std::uint64_t{0};
  for (std::size_t i = 0; i < shards.size(); ++i) {
    auto const& response = responses[i].get();
    if (auto const result = response.combinedResult(); result.fail()) {
      return toClientError(result, shards[i]);
    }
    auto entries = getShardEntries(response);
    if (entries.fail()) {
      return toClientError(entries.result(), shards[i]);
    }
    entryBytes += entries->byteSize();
    shardEntries.push_back(*entries);
  }

  mergeMemory.increase(entryBytes);
  auto const merged =
      mergeLowestRanks(shardEntries, options.seed, options.count);
  // The returned copy stays tracked until the request ends.
  memory.increase(merged.size());
  return VPackString{merged.slice()};
}

}  // namespace

auto sampleOnCoordinator(transaction::Methods& trx,
                         LogicalCollection const& collection,
                         CollectionSampleOptions const& options,
                         CollectionSampleMemory& memory)
    -> async<ResultT<VPackString>> {
  auto* pool =
      collection.vocbase().server().getFeature<NetworkFeature>().pool();
  auto requestOptions = network::RequestOptions{};
  requestOptions.database = collection.vocbase().name();
  // Every shard samples the full count with the same seed: the union of the
  // shards' bottom-k samples contains the bottom-k sample of the collection.
  auto const body = buildShardSampleBody(options);

  auto const shardMap = determineShardsToRead(collection);
  if (auto const begun = co_await beginTransactionOnLeaders(trx, shardMap);
      begun.fail()) {
    co_return begun;
  }

  auto shards = std::vector<ShardID>{};
  auto futures = std::vector<network::FutureRes>{};
  for (auto const& [shard, servers] : shardMap) {
    shards.push_back(shard);
    futures.push_back(sendShardRequest(pool, requestOptions,
                                       buildTransactionHeaders(trx, servers),
                                       body.bufferRef(), shard));
  }
  auto responses = co_await futures::collectAll(std::move(futures));
  co_return mergeShardSamples(shards, responses, options, memory);
}

}  // namespace arangodb
