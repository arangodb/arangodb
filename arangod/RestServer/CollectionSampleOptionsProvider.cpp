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
#include "RestServer/CollectionSampleOptionsProvider.h"

#include "Basics/application-exit.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "ProgramOptions/Parameters.h"
#include "ProgramOptions/ProgramOptions.h"

namespace arangodb {

using namespace arangodb::options;

namespace {

constexpr auto kMinMaxMemoryUsage = std::uint64_t{1} << 20;

}  // namespace

void CollectionSampleOptionsProvider::declareOptionsImpl(
    std::shared_ptr<ProgramOptions> options,
    CollectionSampleFeatureOptions& opts) {
  options->addSection("collection-sample", "Collection sampling");

  options
      ->addOption("--collection-sample.max-count",
                  "Maximum number of documents that a single collection "
                  "sample request can return (0 = no limit).",
                  new UInt64Parameter(&opts.maxCount),
                  makeFlags(Flags::Uncommon, Flags::DefaultNoComponents,
                            Flags::OnCoordinator, Flags::OnSingle))
      .setIntroducedIn(40100)
      .setLongDescription(R"(Requests to `POST /_api/collection/{name}/sample`
with a larger `count` are rejected, also if the collection holds fewer
documents. The value bounds the memory a sample request uses and the size of
its response. It does not bound the work of a request: every request reads
the whole primary index of the collection, also for a small `count`.

If the value is `0`, the `count` is not limited. The memory of sample requests
is limited by `--collection-sample.max-memory-usage`. A request reserves
memory in proportion to its `count`, also if the collection holds fewer
documents.

In a cluster, the Coordinators apply this option.)");

  options
      ->addOption(
          "--collection-sample.max-memory-usage",
          "Maximum memory (in bytes) that all collection sample "
          "requests on this server can use together (0 = no limit).",
          new UInt64Parameter(&opts.maxMemoryUsage),
          makeFlags(Flags::Dynamic, Flags::Uncommon, Flags::DefaultNoComponents,
                    Flags::OnCoordinator, Flags::OnDBServer, Flags::OnSingle))
      .setIntroducedIn(40100)
      .setLongDescription(R"(A sample request fails with HTTP 503 and error
32 (resource limit exceeded) if the memory of all running sample requests
would exceed this value. The client can retry the request later.

The default is 10 % of the RAM size minus 2 GiB, and at least 256 MiB. On
DB-Servers, a request needs memory for the sampled keys of its shard. On
Coordinators, it needs memory for the keys of all shards, about twice, while
the shard results are merged.

If the value is `0`, the memory is not limited. A request with a very large
`count` can then use up the memory of the server, in particular if
`--collection-sample.max-count` is `0` as well. Other values must be at least
1 MiB.)");
}

void CollectionSampleOptionsProvider::validateOptionsImpl(
    std::shared_ptr<ProgramOptions> /*options*/,
    CollectionSampleFeatureOptions& opts) {
  if (opts.maxMemoryUsage != 0 && opts.maxMemoryUsage < kMinMaxMemoryUsage) {
    LOG_TOPIC("5d0b3", FATAL, Logger::CONFIG)
        << "invalid value for --collection-sample.max-memory-usage: must be 0 "
           "(no limit) or at least "
        << kMinMaxMemoryUsage;
    FATAL_ERROR_EXIT();
  }
}

}  // namespace arangodb
