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

#include "ProgramOptions/Parameters.h"
#include "ProgramOptions/ProgramOptions.h"

namespace arangodb {

using namespace arangodb::options;

void CollectionSampleOptionsProvider::declareOptionsImpl(
    std::shared_ptr<ProgramOptions> options,
    CollectionSampleFeatureOptions& opts) {
  options->addSection("collection-sample", "Collection sampling");

  options
      ->addOption(
          "--collection-sample.enabled",
          "Whether the collection sample API is enabled.",
          new BooleanParameter(&opts.enabled),
          makeFlags(Flags::Uncommon, Flags::DefaultNoComponents,
                    Flags::OnCoordinator, Flags::OnDBServer, Flags::OnSingle))
      .setIntroducedIn(40000)
      .setLongDescription(R"(If set to `false`, requests to
`POST /_api/collection/{name}/sample` fail with HTTP 403. In a cluster, set
the same value on Coordinators and DB-Servers: a DB-Server with the API
disabled rejects the shard requests of a Coordinator that has it enabled.)");

  options
      ->addOption(
          "--collection-sample.max-count",
          "Maximum number of documents that a single collection "
          "sample request can return.",
          new UInt64Parameter(&opts.maxCount),
          makeFlags(Flags::Uncommon, Flags::DefaultNoComponents,
                    Flags::OnCoordinator, Flags::OnDBServer, Flags::OnSingle))
      .setIntroducedIn(40000)
      .setLongDescription(R"(Requests to `POST /_api/collection/{name}/sample`
with a larger `count` are rejected, also if the collection holds fewer
documents. The value bounds the memory a sample request uses and the size of
its response. It does not bound the work of a request: every request reads
the whole primary index of the collection, also for a small `count`.

In a cluster, set the same value on Coordinators and DB-Servers: a DB-Server
with a smaller value rejects shard requests that the Coordinator accepted.)");
}

}  // namespace arangodb
