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

#include "Basics/ResultT.h"
#include "Async/async.h"
#include "VocBase/CollectionSample.h"
#include "VocBase/CollectionSampleMemory.h"

namespace arangodb {
namespace transaction {
class Methods;
}
class LogicalCollection;

// Asks every shard for its count, splits options.count over the shards,
// sends one sample request per shard that gets a share, and returns the
// entries of all shards in shard order. Errors from DB servers are returned
// with their error code and the generic message of that code, so that server
// and shard names do not reach the client.
auto sampleOnCoordinator(transaction::Methods& trx,
                         LogicalCollection const& collection,
                         CollectionSampleOptions const& options,
                         CollectionSampleMemory& memory)
    -> async<ResultT<CollectionSample>>;

}  // namespace arangodb
