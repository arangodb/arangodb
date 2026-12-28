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
#include "VocBase/CollectionSampleOptions.h"
#include "VocBase/CollectionSampleMemory.h"

#include <velocypack/String.h>

namespace arangodb {
namespace transaction {
class Methods;
}
class LogicalCollection;

// Sends the unchanged request to every shard of the collection and merges
// their bottom-k samples into the sample of the whole collection. A failed
// shard request fails the sample. The client gets only the error code and
// the generic message of that code, so that server ids and shard names do
// not reach it; the DB-Server's message goes to the Coordinator log.
auto sampleOnCoordinator(transaction::Methods& trx,
                         LogicalCollection const& collection,
                         CollectionSampleOptions const& options,
                         CollectionSampleMemory& memory)
    -> async<ResultT<VPackString>>;

}  // namespace arangodb
