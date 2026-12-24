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

#include "Aql/ExecutionNode/ExecutionNode.h"
#include "Aql/Executor/AqlExecutorTestCase.h"
#include "gtest/gtest.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace arangodb;
using namespace arangodb::aql;

namespace arangodb::tests::aql {
struct TestWalker final : public WalkerWorker<ExecutionNode> {
  std::vector<std::tuple<uint64_t, std::string, bool>> _visitedNode{};

  bool before(ExecutionNode* en) final {
    _visitedNode.emplace_back(
        std::make_tuple(en->id().id(), en->getTypeString(), false));
    return false;
  }

  void after(ExecutionNode* en) final {
    _visitedNode.emplace_back(
        std::make_tuple(en->id().id(), en->getTypeString(), true));
  }
};

class NodeWalkerTest : public AqlExecutorTestCase<false> {
 public:
  // Builds a linear chain of Execution Nodes using the given types in order.
  // If parent is not a nullptr the beginning of the ExecutionNodeChain will be
  // added as dependency to parent. if dependency is not nullptr the end of the
  // ExecutionNodeChain will add it as a dependency.
  auto buildBranch(std::vector<ExecutionNode::NodeType> const& types,
                   ExecutionNode* parent, ExecutionNode* dependency)
      -> std::vector<ExecutionNode*> {
    std::vector<ExecutionNode*> result{};
    TRI_ASSERT(!types.empty());
    for (auto t : types) {
      auto node = generateNodeDummy(t);
      result.emplace_back(node);
      if (parent != nullptr) {
        parent->addDependency(node);
      }
      parent = node;
    }
    if (parent != nullptr && dependency != nullptr) {
      parent->addDependency(dependency);
    }
    return result;
  }
};

struct ExpectedVisits {
  std::vector<std::tuple<uint64_t, std::string, bool>> _expectedVisitedNodes;

  auto addExpectedBackAndForth(std::vector<ExecutionNode*> const& nodes)
      -> void {
    for (auto node : nodes) {
      _expectedVisitedNodes.emplace_back(
          std::make_tuple(node->id().id(), node->getTypeString(), false));
    }

    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
      _expectedVisitedNodes.emplace_back(
          std::make_tuple((*it)->id().id(), (*it)->getTypeString(), true));
    }
  }

  auto addExpectedBefore(std::vector<ExecutionNode*> const& before) -> void {
    for (auto node : before) {
      _expectedVisitedNodes.emplace_back(
          std::make_tuple(node->id().id(), node->getTypeString(), false));
    }
  }

  auto addExpectedAfter(std::vector<ExecutionNode*> const& after) -> void {
    for (auto node : after) {
      _expectedVisitedNodes.emplace_back(
          std::make_tuple(node->id().id(), node->getTypeString(), true));
    }
  }

  auto addExpectedAfterReverse(std::vector<ExecutionNode*> const& after)
      -> void {
    for (auto it = after.rbegin(); it != after.rend(); ++it) {
      _expectedVisitedNodes.emplace_back(
          std::make_tuple((*it)->id().id(), (*it)->getTypeString(), true));
    }
  }

  auto verify(std::vector<std::tuple<uint64_t, std::string, bool>> actualNodes)
      -> void {
    EXPECT_EQ(_expectedVisitedNodes.size(), actualNodes.size());

    size_t position = 0;
    for (auto const& expectedBefore : _expectedVisitedNodes) {
      EXPECT_EQ(actualNodes.at(position), expectedBefore)
          << "Position is " << position;
      position++;
    }
  }
};

TEST_F(NodeWalkerTest, simple_query_walker) {
  auto singleBranch = buildBranch(
      {ExecutionNode::NodeType::RETURN, ExecutionNode::NodeType::ENUMERATE_LIST,
       ExecutionNode::NodeType::SINGLETON},
      nullptr, nullptr);

  TestWalker walker{};

  singleBranch.front()->walk(walker);

  ExpectedVisits tester;
  tester.addExpectedBackAndForth(singleBranch);

  tester.verify(walker._visitedNode);
}

// Builds RETURN -> GATHER -> two branches of `branchTypes` -> `sharedType`
// -> SINGLETON and checks that both branches are walked before the shared node.
auto expectDiamondWalk(NodeWalkerTest& test,
                       std::vector<ExecutionNode::NodeType> const& branchTypes,
                       ExecutionNode::NodeType sharedType) -> void {
  auto queryStart = test.buildBranch(
      {ExecutionNode::NodeType::RETURN, ExecutionNode::NodeType::GATHER},
      nullptr, nullptr);
  auto shared = test.buildBranch(
      {sharedType, ExecutionNode::NodeType::SINGLETON}, nullptr, nullptr);
  auto branch1 =
      test.buildBranch(branchTypes, queryStart.back(), shared.front());
  auto branch2 =
      test.buildBranch(branchTypes, queryStart.back(), shared.front());

  TestWalker walker{};
  queryStart.front()->walk(walker);

  ExpectedVisits tester;
  tester.addExpectedBefore(queryStart);
  tester.addExpectedBefore(branch1);
  tester.addExpectedBefore(branch2);
  tester.addExpectedBackAndForth(shared);
  tester.addExpectedAfterReverse(branch2);
  tester.addExpectedAfterReverse(branch1);
  tester.addExpectedAfterReverse(queryStart);
  tester.verify(walker._visitedNode);
}

TEST_F(NodeWalkerTest, scatter_diamond_visits_all_branches_before_shared_node) {
  expectDiamondWalk(*this,
                    {ExecutionNode::NodeType::REMOTE,
                     ExecutionNode::NodeType::ENUMERATE_COLLECTION,
                     ExecutionNode::NodeType::REMOTE},
                    ExecutionNode::NodeType::SCATTER);
}

TEST_F(NodeWalkerTest, mutex_diamond_visits_all_branches_before_shared_node) {
  expectDiamondWalk(*this,
                    {ExecutionNode::NodeType::ASYNC,
                     ExecutionNode::NodeType::ENUMERATE_COLLECTION,
                     ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                    ExecutionNode::NodeType::MUTEX);
}

TEST_F(NodeWalkerTest, nested_diamonds_across_servers) {
  auto topCoordinatorPart = buildBranch(
      {ExecutionNode::NodeType::SCATTER, ExecutionNode::NodeType::SINGLETON},
      nullptr, nullptr);
  auto scatter = topCoordinatorPart.front();

  auto queryStart = buildBranch(
      {ExecutionNode::NodeType::RETURN, ExecutionNode::NodeType::GATHER},
      nullptr, nullptr);
  auto gather = queryStart.back();

  auto firstDBServerToCoordinator = buildBranch(
      {ExecutionNode::NodeType::MUTEX, ExecutionNode::NodeType::REMOTE},
      nullptr, scatter);
  auto secondDBServerToCoordinator = buildBranch(
      {ExecutionNode::NodeType::MUTEX, ExecutionNode::NodeType::REMOTE},
      nullptr, scatter);

  auto firstCoordinatorToDBServer = buildBranch(
      {ExecutionNode::NodeType::REMOTE, ExecutionNode::NodeType::GATHER},
      gather, nullptr);
  auto secondCoordinatorToDBServer = buildBranch(
      {ExecutionNode::NodeType::REMOTE, ExecutionNode::NodeType::GATHER},
      gather, nullptr);

  auto localMutex_1 = firstDBServerToCoordinator.front();
  auto localGather_1 = firstCoordinatorToDBServer.back();
  auto localBranch_1_1 =
      buildBranch({ExecutionNode::NodeType::ASYNC,
                   ExecutionNode::NodeType::ENUMERATE_COLLECTION,
                   ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                  localGather_1, localMutex_1);
  auto localBranch_1_2 =
      buildBranch({ExecutionNode::NodeType::ASYNC,
                   ExecutionNode::NodeType::ENUMERATE_COLLECTION,
                   ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                  localGather_1, localMutex_1);

  auto localMutex_2 = secondDBServerToCoordinator.front();
  auto localGather_2 = secondCoordinatorToDBServer.back();
  auto localBranch_2_1 =
      buildBranch({ExecutionNode::NodeType::ASYNC,
                   ExecutionNode::NodeType::ENUMERATE_COLLECTION,
                   ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                  localGather_2, localMutex_2);
  auto localBranch_2_2 =
      buildBranch({ExecutionNode::NodeType::ASYNC,
                   ExecutionNode::NodeType::ENUMERATE_COLLECTION,
                   ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                  localGather_2, localMutex_2);
  TestWalker walker{};

  queryStart.front()->walk(walker);

  ExpectedVisits tester;
  // We will first visit all branches in before, and stack them
  tester.addExpectedBefore(queryStart);
  // Visit the first server first
  tester.addExpectedBefore(firstCoordinatorToDBServer);
  // Visit each branch before completing the server
  tester.addExpectedBefore(localBranch_1_1);
  tester.addExpectedBefore(localBranch_1_2);
  // Now add snippet to go back to coordinator
  tester.addExpectedBefore(firstDBServerToCoordinator);
  // Before doing the coordiantor we have to branch back to second dbserver
  tester.addExpectedBefore(secondCoordinatorToDBServer);
  // Visit each branch before completing the server
  tester.addExpectedBefore(localBranch_2_1);
  tester.addExpectedBefore(localBranch_2_2);
  // Now add snippet to go back to coordinator
  tester.addExpectedBefore(secondDBServerToCoordinator);
  // Finish the query
  tester.addExpectedBefore(topCoordinatorPart);

  // Just the same as above, just reversed ordering!

  // Finish the query
  tester.addExpectedAfterReverse(topCoordinatorPart);
  // Now add snippet to go back to coordinator
  tester.addExpectedAfterReverse(secondDBServerToCoordinator);
  // Visit each branch before completing the server
  tester.addExpectedAfterReverse(localBranch_2_2);
  tester.addExpectedAfterReverse(localBranch_2_1);
  // Before doing the coordinator we have to branch back to second dbserver
  tester.addExpectedAfterReverse(secondCoordinatorToDBServer);
  // Now add snippet to go back to coordinator
  tester.addExpectedAfterReverse(firstDBServerToCoordinator);
  // Visit each branch before completing the server
  tester.addExpectedAfterReverse(localBranch_1_2);
  tester.addExpectedAfterReverse(localBranch_1_1);
  // Visit the first server first
  tester.addExpectedAfterReverse(firstCoordinatorToDBServer);
  // We will first visit all branches in before, and stack them
  tester.addExpectedAfterReverse(queryStart);

  tester.verify(walker._visitedNode);
}

// Walks the DAG below `root` and checks the guarantees of the walk: every node
// is visited exactly once, before() of a node comes after before() of all its
// parents, after() of a node comes after after() of all its dependencies, and
// before()/after() calls are properly nested.
auto verifyTopologicalWalk(ExecutionNode* root) -> void {
  TestWalker walker{};
  root->walk(walker);
  auto const& visits = walker._visitedNode;

  std::unordered_map<uint64_t, size_t> beforePosition;
  std::unordered_map<uint64_t, size_t> afterPosition;
  std::vector<uint64_t> open;
  for (size_t i = 0; i < visits.size(); ++i) {
    auto const& [id, type, isAfter] = visits[i];
    if (isAfter) {
      EXPECT_TRUE(afterPosition.emplace(id, i).second)
          << "after() twice for node " << id << " " << type;
      ASSERT_FALSE(open.empty());
      EXPECT_EQ(open.back(), id) << "after() not nested for node " << id;
      open.pop_back();
    } else {
      EXPECT_TRUE(beforePosition.emplace(id, i).second)
          << "before() twice for node " << id << " " << type;
      open.push_back(id);
    }
  }
  EXPECT_TRUE(open.empty());

  std::vector<ExecutionNode*> toCheck{root};
  std::unordered_set<ExecutionNode*> seen{root};
  while (!toCheck.empty()) {
    auto node = toCheck.back();
    toCheck.pop_back();
    auto id = node->id().id();
    ASSERT_TRUE(beforePosition.contains(id)) << "node " << id << " skipped";
    for (auto dep : node->getDependencies()) {
      auto depId = dep->id().id();
      EXPECT_LT(beforePosition[id], beforePosition[depId]);
      EXPECT_LT(afterPosition[depId], afterPosition[id]);
      if (seen.emplace(dep).second) {
        toCheck.push_back(dep);
      }
    }
  }
  EXPECT_EQ(beforePosition.size(), seen.size());
}

TEST_F(NodeWalkerTest, gather_with_branches_that_do_not_meet) {
  // a DB-Server snippet cloned per shard without a Remote at the bottom
  auto queryStart = buildBranch(
      {ExecutionNode::NodeType::RETURN, ExecutionNode::NodeType::GATHER},
      nullptr, nullptr);
  auto gather = queryStart.back();
  auto shard1 = buildBranch(
      {ExecutionNode::NodeType::INDEX, ExecutionNode::NodeType::SINGLETON},
      gather, nullptr);
  auto shard2 = buildBranch(
      {ExecutionNode::NodeType::INDEX, ExecutionNode::NodeType::SINGLETON},
      gather, nullptr);

  TestWalker walker{};
  queryStart.front()->walk(walker);

  ExpectedVisits tester;
  tester.addExpectedBefore(queryStart);
  tester.addExpectedBackAndForth(shard1);
  tester.addExpectedBackAndForth(shard2);
  tester.addExpectedAfterReverse(queryStart);
  tester.verify(walker._visitedNode);
}

TEST_F(NodeWalkerTest, gather_with_some_branches_meeting) {
  auto queryStart = buildBranch(
      {ExecutionNode::NodeType::RETURN, ExecutionNode::NodeType::GATHER},
      nullptr, nullptr);
  auto gather = queryStart.back();
  auto shared = buildBranch(
      {ExecutionNode::NodeType::SCATTER, ExecutionNode::NodeType::SINGLETON},
      nullptr, nullptr);
  auto branch1 = buildBranch({ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                             gather, shared.front());
  auto branch2 = buildBranch({ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
                             gather, shared.front());
  auto branch3 = buildBranch(
      {ExecutionNode::NodeType::INDEX, ExecutionNode::NodeType::SINGLETON},
      gather, nullptr);

  TestWalker walker{};
  queryStart.front()->walk(walker);

  ExpectedVisits tester;
  tester.addExpectedBefore(queryStart);
  tester.addExpectedBefore(branch1);
  tester.addExpectedBefore(branch2);
  tester.addExpectedBackAndForth(shared);
  tester.addExpectedAfter(branch2);
  tester.addExpectedAfter(branch1);
  tester.addExpectedBackAndForth(branch3);
  tester.addExpectedAfterReverse(queryStart);
  tester.verify(walker._visitedNode);
}

TEST_F(NodeWalkerTest, shard_clones_each_with_parallel_traversal_diamond) {
  auto queryStart = buildBranch(
      {ExecutionNode::NodeType::RETURN, ExecutionNode::NodeType::GATHER},
      nullptr, nullptr);
  for (int shard = 0; shard < 2; ++shard) {
    auto bottom = buildBranch(
        {ExecutionNode::NodeType::MUTEX, ExecutionNode::NodeType::SINGLETON},
        nullptr, nullptr);
    auto traversalGather = buildBranch({ExecutionNode::NodeType::GATHER},
                                       queryStart.back(), nullptr);
    for (int branch = 0; branch < 3; ++branch) {
      buildBranch(
          {ExecutionNode::NodeType::ASYNC, ExecutionNode::NodeType::TRAVERSAL,
           ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
          traversalGather.front(), bottom.front());
    }
  }

  verifyTopologicalWalk(queryStart.front());
}

TEST_F(NodeWalkerTest, many_stacked_diamonds_visit_each_node_once) {
  // 20 parallel traversals with 4 branches each: walking every path would
  // take 4^20 steps
  constexpr int numDiamonds = 20;
  constexpr int numBranches = 4;

  ExecutionNode* current =
      generateNodeDummy(ExecutionNode::NodeType::SINGLETON);
  for (int diamond = 0; diamond < numDiamonds; ++diamond) {
    auto mutex =
        buildBranch({ExecutionNode::NodeType::MUTEX}, nullptr, current);
    auto gather =
        buildBranch({ExecutionNode::NodeType::GATHER}, nullptr, nullptr);
    for (int branch = 0; branch < numBranches; ++branch) {
      buildBranch(
          {ExecutionNode::NodeType::ASYNC, ExecutionNode::NodeType::TRAVERSAL,
           ExecutionNode::NodeType::DISTRIBUTE_CONSUMER},
          gather.front(), mutex.front());
    }
    current = gather.front();
  }
  auto returnNode =
      buildBranch({ExecutionNode::NodeType::RETURN}, nullptr, current);

  verifyTopologicalWalk(returnNode.front());
}

TEST_F(NodeWalkerTest, chain_longer_than_the_buffered_entries) {
  std::vector<ExecutionNode::NodeType> types(
      5000, ExecutionNode::NodeType::CALCULATION);
  types.front() = ExecutionNode::NodeType::RETURN;
  types.back() = ExecutionNode::NodeType::SINGLETON;
  auto chain = buildBranch(types, nullptr, nullptr);

  TestWalker walker{};
  chain.front()->walk(walker);

  ExpectedVisits tester;
  tester.addExpectedBackAndForth(chain);
  tester.verify(walker._visitedNode);
}

}  // namespace arangodb::tests::aql
