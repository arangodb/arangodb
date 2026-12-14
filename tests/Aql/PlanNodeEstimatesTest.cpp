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

#include "gtest/gtest.h"

#include <memory>
#include <string>
#include <unordered_map>

#include <velocypack/Builder.h>
#include <velocypack/Iterator.h>
#include <velocypack/Parser.h>
#include <velocypack/Slice.h>

#include "Mocks/CollectionDescriptors.h"
#include "Mocks/Servers.h"

#include "Aql/ExecutionNode/ExecutionNode.h"
#include "Aql/ExecutionPlan.h"
#include "Aql/Query.h"
#include "Aql/QueryOptions.h"
#include "Aql/QueryString.h"
#include "Aql/WalkerWorker.h"
#include "Transaction/OperationOrigin.h"
#include "Transaction/StandaloneContext.h"
#include "Utils/ExecContext.h"
#include "Utils/OperationOptions.h"
#include "Utils/SingleCollectionTransaction.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/VocbaseInfo.h"
#include "VocBase/vocbase.h"

using namespace arangodb;
using namespace arangodb::aql;
using namespace arangodb::tests;
using namespace arangodb::velocypack;

namespace {

class PlanNodeEstimatesTest : public ::testing::Test {
 protected:
  mocks::MockAqlServer server{false};
  std::unique_ptr<TRI_vocbase_t> vocbase;

  void SetUp() override {
    server.startFeatures();

    CreateDatabaseInfo info(server.server(), ExecContext::current());
    info.load("testVocbase", 2);
    vocbase = std::make_unique<TRI_vocbase_t>(std::move(info), server.engine());

    auto collection =
        vocbase->createCollection(testCollectionDescriptor("testCollection"));
    ASSERT_NE(nullptr, collection);

    OperationOptions options;
    SingleCollectionTransaction trx(
        transaction::StandaloneContext::create(
            *vocbase, transaction::OperationOriginTestCase{}),
        *collection, AccessMode::Type::WRITE);
    EXPECT_TRUE(trx.begin().ok());
    for (std::size_t i = 0; i < 20; ++i) {
      auto doc = Parser::fromJson("{ \"val\": " + std::to_string(i) + " }");
      EXPECT_TRUE(trx.insert(collection->name(), doc->slice(), options).ok());
    }
    EXPECT_TRUE(trx.commit().ok());
  }

  /// @brief the plan a query was optimised to. the query must outlive the use
  /// of the pointer, because it owns the plan.
  ExecutionPlan* planOf(std::shared_ptr<Query>& query,
                        std::string const& queryString) {
    auto ctx = std::make_shared<transaction::StandaloneContext>(
        *vocbase, transaction::OperationOriginTestCase{});
    query = Query::create(ctx, QueryString(queryString), nullptr,
                          QueryOptions(Parser::fromJson("{}")->slice()));
    auto result = query->executeSync();
    EXPECT_TRUE(result.result.ok()) << result.result.errorMessage();
    auto plan = query->plan();
    EXPECT_NE(nullptr, plan);
    return plan;
  }
};

/// @brief collects every plan node it reaches, by node id
struct NodeById : public WalkerWorker<ExecutionNode, WalkerUniqueness::Unique> {
  void after(ExecutionNode* node) override {
    byId.emplace(node->id().id(), node);
  }

  std::unordered_map<uint64_t, ExecutionNode*> byId;
};

TEST_F(PlanNodeEstimatesTest, testPlanRestoredFromSliceKeepsItsEstimates) {
  std::shared_ptr<Query> query;
  auto plan = planOf(query,
                     "FOR d IN testCollection FILTER d.val > 5 "
                     "COLLECT v = d.val WITH COUNT INTO n "
                     "RETURN n");
  ASSERT_NE(nullptr, plan);

  velocypack::Builder builder;
  plan->toVelocyPack(
      builder,
      ExecutionPlan::buildSerializationFlags(/*verbose*/ true,
                                             /*includeInternals*/ true,
                                             /*explainRegisters*/ false),
      [](velocypack::Builder&) {});
  auto const serialized = builder.slice();

  auto restored =
      ExecutionPlan::instantiateFromVelocyPack(plan->getAst(), serialized);
  ASSERT_NE(nullptr, restored);

  NodeById before;
  plan->root()->walk(before);
  NodeById after;
  restored->root()->walk(after);

  ASSERT_FALSE(before.byId.empty());
  ASSERT_EQ(before.byId.size(), after.byId.size());

  auto const serializedNodes = serialized.get("nodes");
  ASSERT_TRUE(serializedNodes.isArray());
  for (auto const& node : VPackArrayIterator(serializedNodes)) {
    auto const id = node.get("id").getNumericValue<uint64_t>();
    auto const found = after.byId.find(id);
    ASSERT_NE(found, after.byId.end()) << "node " << id << " is gone";
    // getCost below would otherwise ask the finished optimizer for one
    ASSERT_TRUE(found->second->hasCostEstimate()) << "node " << id;
    EXPECT_EQ(static_cast<std::size_t>(
                  node.get("estimatedNrItems").getNumericValue<uint64_t>()),
              found->second->getCost().estimatedNrItems)
        << "node " << id;
    EXPECT_DOUBLE_EQ(node.get("estimatedCost").getNumericValue<double>(),
                     found->second->getCost().estimatedCost)
        << "node " << id;
  }
}

TEST_F(PlanNodeEstimatesTest, testPlanRestoredWithoutEstimatesCarriesNone) {
  std::shared_ptr<Query> query;
  auto plan = planOf(query, "FOR d IN testCollection RETURN d.val");
  ASSERT_NE(nullptr, plan);

  velocypack::Builder builder;
  // the estimates are one flag of the serialisation. a plan that arrives
  // without them has none, and is not given newly made ones.
  plan->toVelocyPack(
      builder,
      ExecutionNode::SERIALIZE_DETAILS | ExecutionNode::SERIALIZE_PARENTS,
      [](velocypack::Builder&) {});

  auto restored =
      ExecutionPlan::instantiateFromVelocyPack(plan->getAst(), builder.slice());
  ASSERT_NE(nullptr, restored);

  NodeById after;
  restored->root()->walk(after);
  ASSERT_FALSE(after.byId.empty());
  for (auto const& [id, node] : after.byId) {
    EXPECT_FALSE(node->hasCostEstimate()) << "node " << id;
  }
}

}  // namespace
