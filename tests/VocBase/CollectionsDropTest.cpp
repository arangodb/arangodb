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
////////////////////////////////////////////////////////////////////////////////

// Unit tests for methods::Collections::drop under RBAC. Dropping a collection
// checks that it is not part of a graph, which reads the _graphs system
// collection. That read is server-internal: a user who may drop the collection
// must not additionally need read access to _graphs.

#include "gtest/gtest.h"

#include <memory>
#include <span>
#include <string>
#include <variant>

#include "Auth/AuthMode.h"
#include "Auth/Rbac/Service.h"
#include "Basics/StaticStrings.h"
#include "Basics/voc-errors.h"
#include "Graph/Graph.h"
#include "Graph/GraphManager.h"
#include "Mocks/CollectionDescriptors.h"
#include "Mocks/ExecContextFactory.h"
#include "Mocks/Servers.h"
#include "Transaction/OperationOrigin.h"
#include "Utils/ExecContext.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/Methods/Collections.h"
#include "VocBase/vocbase.h"

using namespace arangodb;

namespace {

/**
 * Authorization service that permits everything except reading _graphs
 */
struct GraphsReadDenyingService : rbac::Service {
  auto check(rbac::JwtToken const& /*token*/,
             std::span<rbac::ActionResource const> queries) -> Result override {
    for (auto const& query : queries) {
      auto const* const collection =
          std::get_if<rbac::resources::Collection>(&query.resource);
      if (query.action == rbac::Action::Read && collection != nullptr &&
          collection->name == StaticStrings::GraphsCollection) {
        return {TRI_ERROR_FORBIDDEN};
      }
    }
    return {};
  }
};

/**
 * Single server with a _graphs collection and one user collection
 *
 * Requests are authorized via RBAC as a user who may do everything except
 * read _graphs.
 */
struct CollectionsDropRbacTest : ::testing::Test {
  static constexpr auto collectionName = "droppable";

  tests::mocks::MockAqlServer server;
  GraphsReadDenyingService service;
  // RBAC implies a hardened REST API
  std::shared_ptr<ExecContext> userContext =
      tests::mocks::createSharedExecContext(
          AuthMode{AuthMode::Rbac{service, "user", "token", ApiVersion::V1}},
          true, VocbasePtr{nullptr});

  CollectionsDropRbacTest() {
    auto graphsDescriptor =
        tests::testCollectionDescriptor(StaticStrings::GraphsCollection);
    graphsDescriptor.constant.isSystem = true;
    server.getSystemDatabase().createCollection(graphsDescriptor);
    server.getSystemDatabase().createCollection(
        tests::testCollectionDescriptor(collectionName));
  }
};

}  // namespace

// Guards the fixture: if the user could read _graphs, the test below would
// pass without testing anything.
TEST_F(CollectionsDropRbacTest, user_cannot_read_graphs) {
  auto const scope = ExecContextScope{userContext};

  auto const result =
      graph::GraphManager{server.getSystemDatabase(),
                          transaction::OperationOriginTestCase{}}
          .applyOnAllGraphs(
              [](std::unique_ptr<graph::Graph>) { return Result{}; });

  EXPECT_EQ(result.errorNumber(), TRI_ERROR_FORBIDDEN) << result.errorMessage();
}

TEST_F(CollectionsDropRbacTest, drops_collection_when_user_cannot_read_graphs) {
  auto const scope = ExecContextScope{userContext};
  auto const collection =
      server.getSystemDatabase().lookupCollection(collectionName);
  ASSERT_NE(collection, nullptr);

  auto const result =
      methods::Collections::drop(*collection, CollectionDropOptions{});

  EXPECT_TRUE(result.ok()) << result.errorMessage();
  EXPECT_EQ(server.getSystemDatabase().lookupCollection(collectionName),
            nullptr);
}
