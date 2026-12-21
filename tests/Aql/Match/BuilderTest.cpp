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

#include "Aql/Match/MatchTestHelper.h"

#include "Aql/AstNode.h"
#include "Aql/AttributeNamePath.h"
#include "Aql/ExecutionNode/CalculationNode.h"
#include "Aql/ExecutionNode/EnumerateCollectionNode.h"
#include "Aql/ExecutionNode/ExecutionNode.h"
#include "Aql/ExecutionNode/FilterNode.h"
#include "Aql/ExecutionNode/TraversalNode.h"
#include "Aql/ExecutionPlan.h"
#include "Aql/Expression.h"
#include "Aql/Optimizer/Utils/FindProjections.h"
#include "Aql/QueryWarnings.h"
#include "Aql/TypedAstNodes.h"
#include "Basics/voc-errors.h"
#include "Containers/FlatHashSet.h"
#include "Containers/SmallVector.h"
#include "Graph/TraverserOptions.h"

#include <string_view>
#include <vector>

using namespace arangodb::aql;
using namespace arangodb::aql::match;
using namespace arangodb::tests::aql::match;

namespace {

class BuilderTest : public MatchTestFixture {};

TraversalNode* firstTraversal(ExecutionPlan const& plan) {
  arangodb::containers::SmallVector<ExecutionNode*, 8> nodes;
  plan.findNodesOfType(nodes, ExecutionNode::TRAVERSAL, true);
  if (nodes.empty()) {
    return nullptr;
  }
  return ExecutionNode::castTo<TraversalNode*>(nodes.front());
}

std::vector<EnumerateCollectionNode*> enumerateCollections(
    ExecutionPlan const& plan) {
  arangodb::containers::SmallVector<ExecutionNode*, 8> nodes;
  plan.findNodesOfType(nodes, ExecutionNode::ENUMERATE_COLLECTION, true);
  std::vector<EnumerateCollectionNode*> enumerates;
  enumerates.reserve(nodes.size());
  for (ExecutionNode* node : nodes) {
    enumerates.push_back(ExecutionNode::castTo<EnumerateCollectionNode*>(node));
  }
  return enumerates;
}

// Attributes reduce-extraction-to-projection would keep for this scan.
// findProjections walks every later use of the enumerate output, which is the
// same input that rule uses before it sets storage projections.
struct InferredProjections {
  bool safe{false};
  arangodb::containers::FlatHashSet<AttributeNamePath> attributes;
};

InferredProjections inferProjections(EnumerateCollectionNode* node) {
  InferredProjections inferred;
  inferred.safe = optimizer::findProjections(
      node, node->outVariable(), /*expectedAttribute*/ "",
      /*excludeStartNodeFilterCondition*/ false, inferred.attributes);
  return inferred;
}

bool containsAttribute(
    arangodb::containers::FlatHashSet<AttributeNamePath> const& attributes,
    std::string_view name) {
  for (auto const& attribute : attributes) {
    auto const& path = attribute.get();
    if (path.size() == 1 && path[0] == name) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST_F(BuilderTest, simpleVertexEnumeratesCollection) {
  auto parsed = parseMatch("MATCH (v :vc) RETURN v");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::ENUMERATE_COLLECTION), 1U);
  EXPECT_EQ(0U, countNodesOfType(*plan, ExecutionNode::TRAVERSAL));
}

TEST_F(BuilderTest, explicitOneToOneUsesEnumerateNotTraversal) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec * 1..1 ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::ENUMERATE_COLLECTION), 2U);
  EXPECT_EQ(0U, countNodesOfType(*plan, ExecutionNode::TRAVERSAL));
}

TEST_F(BuilderTest, explicitOneToOneMultiCollectionUsesFixedTraversal) {
  auto parsed = parseMatch(
      "MATCH (v :vc) -[ e :ec|ec2 * 1..1 ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto* traversal = firstTraversal(*plan);
  ASSERT_NE(nullptr, traversal);
  ASSERT_NE(nullptr, traversal->options());
  EXPECT_EQ(1U, traversal->options()->minDepth);
  EXPECT_EQ(1U, traversal->options()->maxDepth);
  // The edge variable is the edge document, not a path object.
  EXPECT_EQ(nullptr, traversal->pathOutVariable());
}

TEST_F(BuilderTest, fixedLengthSingleCollectionUsesEnumerateNotTraversal) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::ENUMERATE_COLLECTION), 2U);
  EXPECT_EQ(0U, countNodesOfType(*plan, ExecutionNode::TRAVERSAL));
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::FILTER), 1U);
}

namespace {

bool isAncestorOf(ExecutionNode const* ancestor, ExecutionNode const* node) {
  while (node != nullptr) {
    if (node == ancestor) {
      return true;
    }
    auto const& deps = node->getDependencies();
    if (deps.empty()) {
      return false;
    }
    node = deps.front();
  }
  return false;
}

EnumerateCollectionNode* findEnumerateByOutName(ExecutionPlan const& plan,
                                                std::string_view name) {
  for (auto* node : enumerateCollections(plan)) {
    if (node->outVariable() != nullptr && node->outVariable()->name == name) {
      return node;
    }
  }
  return nullptr;
}

CalculationNode* filterCalculation(FilterNode const* filter) {
  auto const& deps = filter->getDependencies();
  if (deps.size() != 1 ||
      deps.front()->getType() != ExecutionNode::CALCULATION) {
    return nullptr;
  }
  return ExecutionNode::castTo<CalculationNode*>(deps.front());
}

bool expressionMentionsAttribute(AstNode const* node, std::string_view attr) {
  if (node == nullptr) {
    return false;
  }
  if (node->type == NODE_TYPE_ATTRIBUTE_ACCESS &&
      node->getStringView() == attr) {
    return true;
  }
  for (size_t i = 0; i < node->numMembers(); ++i) {
    if (expressionMentionsAttribute(node->getMemberUnchecked(i), attr)) {
      return true;
    }
  }
  return false;
}

FilterNode* findJoinFilterExcluding(ExecutionPlan const& plan,
                                    std::string_view attrA,
                                    std::string_view attrB,
                                    std::string_view excluded) {
  arangodb::containers::SmallVector<ExecutionNode*, 8> nodes;
  plan.findNodesOfType(nodes, ExecutionNode::FILTER, true);
  for (ExecutionNode* node : nodes) {
    auto* filter = ExecutionNode::castTo<FilterNode*>(node);
    auto* calc = filterCalculation(filter);
    if (calc == nullptr || calc->expression() == nullptr) {
      continue;
    }
    AstNode const* expr = calc->expression()->node();
    if (expressionMentionsAttribute(expr, attrA) &&
        expressionMentionsAttribute(expr, attrB) &&
        !expressionMentionsAttribute(expr, excluded)) {
      return filter;
    }
  }
  return nullptr;
}

AstNode const* filterExpr(FilterNode const* filter) {
  auto* calc = filterCalculation(filter);
  if (calc == nullptr || calc->expression() == nullptr) {
    return nullptr;
  }
  return calc->expression()->node();
}

bool allMembersHaveType(AstNode const* node, AstNodeType type) {
  if (node == nullptr || node->numMembers() == 0) {
    return false;
  }
  for (size_t i = 0; i < node->numMembers(); ++i) {
    if (node->getMemberUnchecked(i)->type != type) {
      return false;
    }
  }
  return true;
}

void expectEndpointPlacement(ExecutionPlan const& plan,
                             FilterNode const* sourceEdgeFilter,
                             FilterNode const* edgeTargetFilter) {
  auto* edgeEnum = findEnumerateByOutName(plan, "e");
  auto* targetEnum = findEnumerateByOutName(plan, "w");
  ASSERT_NE(nullptr, edgeEnum);
  ASSERT_NE(nullptr, targetEnum);
  ASSERT_NE(nullptr, sourceEdgeFilter);
  ASSERT_NE(nullptr, edgeTargetFilter);
  EXPECT_NE(sourceEdgeFilter, edgeTargetFilter);
  EXPECT_TRUE(isAncestorOf(edgeEnum, sourceEdgeFilter));
  EXPECT_TRUE(isAncestorOf(sourceEdgeFilter, targetEnum));
  EXPECT_TRUE(isAncestorOf(targetEnum, edgeTargetFilter));
}

}  // namespace

// Apply the source edge filter before enumerating the target vertex,
// followed by the edge target filter. Verified in the MATCH generated plan
// without optimizer involvement.
TEST_F(BuilderTest, fixedLengthEndpointFiltersPlacedEarliest) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto* sourceEdgeFilter =
      findJoinFilterExcluding(*plan, "_id", "_from", "_to");
  auto* edgeTargetFilter =
      findJoinFilterExcluding(*plan, "_to", "_id", "_from");
  ASSERT_NE(nullptr, sourceEdgeFilter);
  ASSERT_NE(nullptr, edgeTargetFilter);
  expectEndpointPlacement(*plan, sourceEdgeFilter, edgeTargetFilter);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, filterExpr(sourceEdgeFilter)->type);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, filterExpr(edgeTargetFilter)->type);
}

TEST_F(BuilderTest, fixedLengthInboundEndpointFiltersPlacedEarliest) {
  auto parsed =
      parseMatch("MATCH (v :vc) <-[ e :ec ]- (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto* sourceEdgeFilter =
      findJoinFilterExcluding(*plan, "_id", "_to", "_from");
  auto* edgeTargetFilter =
      findJoinFilterExcluding(*plan, "_from", "_id", "_to");
  ASSERT_NE(nullptr, sourceEdgeFilter);
  ASSERT_NE(nullptr, edgeTargetFilter);
  expectEndpointPlacement(*plan, sourceEdgeFilter, edgeTargetFilter);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, filterExpr(sourceEdgeFilter)->type);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, filterExpr(edgeTargetFilter)->type);
}

TEST_F(BuilderTest, fixedLengthAnyEndpointFiltersPreservePairing) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec ]- (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  arangodb::containers::SmallVector<ExecutionNode*, 8> filters;
  plan->findNodesOfType(filters, ExecutionNode::FILTER, true);
  FilterNode* sourceEdgeFilter = nullptr;
  FilterNode* edgeTargetFilter = nullptr;
  for (ExecutionNode* node : filters) {
    auto* filter = ExecutionNode::castTo<FilterNode*>(node);
    AstNode const* expr = filterExpr(filter);
    if (expr == nullptr || expr->type != NODE_TYPE_OPERATOR_BINARY_OR) {
      continue;
    }
    if (allMembersHaveType(expr, NODE_TYPE_OPERATOR_BINARY_EQ)) {
      sourceEdgeFilter = filter;
    } else if (allMembersHaveType(expr, NODE_TYPE_OPERATOR_BINARY_AND)) {
      edgeTargetFilter = filter;
    }
  }
  ASSERT_NE(nullptr, sourceEdgeFilter);
  ASSERT_NE(nullptr, edgeTargetFilter);
  expectEndpointPlacement(*plan, sourceEdgeFilter, edgeTargetFilter);
  AstNode const* sourceExpr = filterExpr(sourceEdgeFilter);
  AstNode const* targetExpr = filterExpr(edgeTargetFilter);
  ASSERT_NE(nullptr, sourceExpr);
  ASSERT_NE(nullptr, targetExpr);
  EXPECT_TRUE(expressionMentionsAttribute(sourceExpr, "_from"));
  EXPECT_TRUE(expressionMentionsAttribute(sourceExpr, "_to"));
  EXPECT_TRUE(expressionMentionsAttribute(targetExpr, "_from"));
  EXPECT_TRUE(expressionMentionsAttribute(targetExpr, "_to"));
}

TEST_F(BuilderTest, multiHopEndpointFiltersPlacedPerRelationship) {
  auto parsed = parseMatch(
      "MATCH (a :vc) -[ e1 :ec ]-> (b :vc) -[ e2 :ec ]-> (c :vc) "
      "RETURN [a, e1, b, e2, c]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto* e1 = findEnumerateByOutName(*plan, "e1");
  auto* b = findEnumerateByOutName(*plan, "b");
  auto* e2 = findEnumerateByOutName(*plan, "e2");
  auto* c = findEnumerateByOutName(*plan, "c");
  ASSERT_NE(nullptr, e1);
  ASSERT_NE(nullptr, b);
  ASSERT_NE(nullptr, e2);
  ASSERT_NE(nullptr, c);

  // Each hop contributes its own source edge filter before the next vertex.
  EXPECT_TRUE(isAncestorOf(e1, b));
  EXPECT_TRUE(isAncestorOf(b, e2));
  EXPECT_TRUE(isAncestorOf(e2, c));

  arangodb::containers::SmallVector<ExecutionNode*, 8> filters;
  plan->findNodesOfType(filters, ExecutionNode::FILTER, true);
  size_t joinFilters = 0;
  for (ExecutionNode* node : filters) {
    auto* filter = ExecutionNode::castTo<FilterNode*>(node);
    auto* calc = filterCalculation(filter);
    if (calc == nullptr || calc->expression() == nullptr) {
      continue;
    }
    AstNode const* expr = calc->expression()->node();
    bool mentionsFrom = expressionMentionsAttribute(expr, "_from");
    bool mentionsTo = expressionMentionsAttribute(expr, "_to");
    if (mentionsFrom || mentionsTo) {
      ++joinFilters;
    }
  }
  // Two hops × (source edge + edge target) = 4 endpoint filters.
  EXPECT_EQ(4U, joinFilters);

  // First hop's source edge filter must sit between e1 and b.
  bool sawSourceBeforeB = false;
  for (ExecutionNode* node : filters) {
    auto* filter = ExecutionNode::castTo<FilterNode*>(node);
    auto* calc = filterCalculation(filter);
    if (calc == nullptr || calc->expression() == nullptr) {
      continue;
    }
    AstNode const* expr = calc->expression()->node();
    if (expressionMentionsAttribute(expr, "_from") &&
        expressionMentionsAttribute(expr, "_id") &&
        !expressionMentionsAttribute(expr, "_to") && isAncestorOf(e1, filter) &&
        isAncestorOf(filter, b)) {
      sawSourceBeforeB = true;
    }
  }
  EXPECT_TRUE(sawSourceBeforeB);
}

TEST_F(BuilderTest, fixedLengthMultiCollectionUsesTraversal) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec|ec2 ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::TRAVERSAL), 1U);
}

TEST_F(BuilderTest, variableLengthBoundedRangeUsesTraversal) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec * 1..3 ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto* traversal = firstTraversal(*plan);
  ASSERT_NE(nullptr, traversal);
  ASSERT_NE(nullptr, traversal->options());
  EXPECT_EQ(1U, traversal->options()->minDepth);
  EXPECT_EQ(3U, traversal->options()->maxDepth);
}

TEST_F(BuilderTest, explicitFixedRangeUsesTraversalNotDefaultOneHop) {
  auto parsed =
      parseMatch("MATCH (v :vc) -[ e :ec * 2..2 ]-> (w :vc) RETURN [v, e, w]");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto* traversal = firstTraversal(*plan);
  ASSERT_NE(nullptr, traversal);
  ASSERT_NE(nullptr, traversal->options());
  EXPECT_EQ(2U, traversal->options()->minDepth);
  EXPECT_EQ(2U, traversal->options()->maxDepth);
}

TEST_F(BuilderTest, pathVariableAddsCalculation) {
  auto parsed = parseMatch("MATCH p = (v :vc) -[ e :ec ]-> (w :vc) RETURN p");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::CALCULATION), 1U);
}

TEST_F(BuilderTest, laterCommaPatternReadsFullDocumentNotProjection) {
  auto parsed = parseMatch(
      "MATCH (u :vc {_key: 'u1'} RETURN name), "
      "(w :vc WHERE w.age == u.age) RETURN w");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  arangodb::containers::SmallVector<ExecutionNode*, 8> nodes;
  plan->findNodesOfType(nodes, ExecutionNode::CALCULATION, true);

  bool sawAgeComparison = false;
  bool sawProjectionOfU = false;
  for (ExecutionNode* node : nodes) {
    auto* calc = ExecutionNode::castTo<CalculationNode*>(node);
    if (calc->outVariable() != nullptr && calc->outVariable()->name == "u") {
      sawProjectionOfU = true;
    }
    AstNode const* expr = calc->expression()->node();
    if (expr == nullptr || expr->type != NODE_TYPE_OPERATOR_BINARY_EQ) {
      continue;
    }
    ast::RelationalOperatorNode eq(expr);
    AstNode const* left = eq.getLeft();
    AstNode const* right = eq.getRight();
    if (left->type != NODE_TYPE_ATTRIBUTE_ACCESS ||
        right->type != NODE_TYPE_ATTRIBUTE_ACCESS) {
      continue;
    }
    ast::AttributeAccessNode leftAccess(left);
    ast::AttributeAccessNode rightAccess(right);
    if (leftAccess.getAttributeName() != "age" ||
        rightAccess.getAttributeName() != "age") {
      continue;
    }
    ASSERT_EQ(NODE_TYPE_REFERENCE, leftAccess.getObject()->type);
    ASSERT_EQ(NODE_TYPE_REFERENCE, rightAccess.getObject()->type);
    auto leftName =
        ast::ReferenceNode(leftAccess.getObject()).getVariable()->name;
    auto rightName =
        ast::ReferenceNode(rightAccess.getObject()).getVariable()->name;
    EXPECT_EQ("w", leftName);
    EXPECT_NE("u", rightName);
    sawAgeComparison = true;
  }

  EXPECT_TRUE(sawProjectionOfU);
  EXPECT_TRUE(sawAgeComparison);
}

TEST_F(BuilderTest, inPatternProjectionAddsCalculation) {
  auto parsed =
      parseMatch("MATCH (v :vc RETURN name) -[ e :ec ]-> (w :vc) RETURN v");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_GE(countNodesOfType(*plan, ExecutionNode::CALCULATION), 1U);
}

// The projection calculation already exposes _id and _key as
// attribute accesses, so the optimizer infers them without a build time push.
TEST_F(BuilderTest, optimizerInfersInlineProjectionAttributes) {
  auto parsed = parseMatch("MATCH (v :vc RETURN _key) RETURN v");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto enumerates = enumerateCollections(*plan);
  ASSERT_EQ(1U, enumerates.size());
  EXPECT_TRUE(enumerates[0]->projections().empty());

  auto inferred = inferProjections(enumerates[0]);
  ASSERT_TRUE(inferred.safe);
  EXPECT_TRUE(containsAttribute(inferred.attributes, "_id"));
  EXPECT_TRUE(containsAttribute(inferred.attributes, "_key"));
  EXPECT_EQ(2U, inferred.attributes.size());
}

// WHERE is a calculation on the same enumerate output, so its attribute is
// included together with the projection attributes.
TEST_F(BuilderTest, optimizerInfersWhereAttribute) {
  auto parsed = parseMatch("MATCH (v :vc WHERE v.j == 0 RETURN _key) RETURN v");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto enumerates = enumerateCollections(*plan);
  ASSERT_EQ(1U, enumerates.size());
  EXPECT_TRUE(enumerates[0]->projections().empty());

  auto inferred = inferProjections(enumerates[0]);
  ASSERT_TRUE(inferred.safe);
  EXPECT_TRUE(containsAttribute(inferred.attributes, "_id"));
  EXPECT_TRUE(containsAttribute(inferred.attributes, "_key"));
  EXPECT_TRUE(containsAttribute(inferred.attributes, "j"));
  EXPECT_EQ(3U, inferred.attributes.size());
}

// No inline projection. RETURN v.name is an ordinary attribute access, which
// reduce-extraction-to-projection already rewrites.
TEST_F(BuilderTest, optimizerInfersReturnedAttributeWithoutInlineProjection) {
  auto parsed = parseMatch("MATCH (v :vc) RETURN v.name");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto enumerates = enumerateCollections(*plan);
  ASSERT_EQ(1U, enumerates.size());
  EXPECT_TRUE(enumerates[0]->projections().empty());

  auto inferred = inferProjections(enumerates[0]);
  ASSERT_TRUE(inferred.safe);
  EXPECT_TRUE(containsAttribute(inferred.attributes, "name"));
  EXPECT_EQ(1U, inferred.attributes.size());
}

// Returning the whole document is not safe.
TEST_F(BuilderTest, optimizerKeepsFullDocumentWhenVariableIsReturned) {
  auto parsed = parseMatch("MATCH (v :vc) RETURN v");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  auto enumerates = enumerateCollections(*plan);
  ASSERT_EQ(1U, enumerates.size());
  EXPECT_TRUE(enumerates[0]->projections().empty());

  auto inferred = inferProjections(enumerates[0]);
  EXPECT_FALSE(inferred.safe);
}

// A later pattern reads u.age from the full document, not from u's projection.
// A scan of only u's RETURN list would miss age, findProjections does not.
TEST_F(BuilderTest, optimizerInfersAttributeUsedByLaterPattern) {
  auto parsed = parseMatch(
      "MATCH (u :vc {_key: 'u1'} RETURN name), "
      "(w :vc WHERE w.age == u.age) RETURN w");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  bool sawAgeOnProjectedDocument = false;
  for (EnumerateCollectionNode* node : enumerateCollections(*plan)) {
    EXPECT_TRUE(node->projections().empty());
    auto inferred = inferProjections(node);
    if (!inferred.safe || !containsAttribute(inferred.attributes, "age")) {
      continue;
    }
    sawAgeOnProjectedDocument = true;
    EXPECT_TRUE(containsAttribute(inferred.attributes, "_id"));
    EXPECT_TRUE(containsAttribute(inferred.attributes, "_key"));
    EXPECT_TRUE(containsAttribute(inferred.attributes, "name"));
  }
  EXPECT_TRUE(sawAgeOnProjectedDocument);
}

TEST_F(BuilderTest, excludedProjectionAttributeAccessWarns) {
  auto parsed = parseMatch("MATCH (v :vc RETURN _key) RETURN v.age");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto warnings = parsed.queryContext->warnings().all();
  ASSERT_EQ(1U, warnings.size());
  EXPECT_EQ(TRI_ERROR_QUERY_MATCH_EXCLUDED_ATTRIBUTE, warnings.front().first);
  EXPECT_NE(std::string::npos, warnings.front().second.find("age"));
  EXPECT_NE(std::string::npos, warnings.front().second.find("v"));
}

TEST_F(BuilderTest, keptProjectionAttributeAccessDoesNotWarn) {
  auto parsed = parseMatch("MATCH (v :vc RETURN i) RETURN v.i");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}

TEST_F(BuilderTest, excludedNestedProjectionAttributeAccessWarns) {
  // Deep excluded access warns on the shortest excluded prefix ("profile").
  auto parsed = parseMatch("MATCH (v :vc RETURN i) RETURN v.profile.a.b.c");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto warnings = parsed.queryContext->warnings().all();
  ASSERT_EQ(1U, warnings.size());
  EXPECT_EQ(TRI_ERROR_QUERY_MATCH_EXCLUDED_ATTRIBUTE, warnings.front().first);
  EXPECT_NE(std::string::npos, warnings.front().second.find("profile"));
  EXPECT_EQ(std::string::npos, warnings.front().second.find("profile.a"));
  EXPECT_NE(std::string::npos, warnings.front().second.find("v"));
}

TEST_F(BuilderTest, keptNestedProjectionAttributeAccessDoesNotWarn) {
  // Keeping the parent object covers nested reads such as v.profile.a.b.c.
  auto parsed =
      parseMatch("MATCH (v :vc RETURN profile) RETURN v.profile.a.b.c");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}

TEST_F(BuilderTest, keptNestedPathPrefixAccessDoesNotWarn) {
  // Keeping profile.a.b.c also allows reading parent prefixes (v.profile).
  auto parsed =
      parseMatch("MATCH (v :vc RETURN profile.a.b.c) RETURN v.profile");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}

TEST_F(BuilderTest, mandatoryProjectionAttributeAccessDoesNotWarn) {
  auto parsed = parseMatch("MATCH (v :vc RETURN _key) RETURN v._id");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}

TEST_F(BuilderTest, excludedEdgeProjectionAttributeAccessWarns) {
  auto parsed =
      parseMatch("MATCH (u :vc)-[e :ec RETURN i]->(v :vc) RETURN e.j");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto warnings = parsed.queryContext->warnings().all();
  ASSERT_EQ(1U, warnings.size());
  EXPECT_EQ(TRI_ERROR_QUERY_MATCH_EXCLUDED_ATTRIBUTE, warnings.front().first);
  EXPECT_NE(std::string::npos, warnings.front().second.find("j"));
  EXPECT_NE(std::string::npos, warnings.front().second.find("e"));
}

TEST_F(BuilderTest, keptEdgeProjectionAttributeAccessDoesNotWarn) {
  auto parsed =
      parseMatch("MATCH (u :vc)-[e :ec RETURN i]->(v :vc) RETURN e.i");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}

TEST_F(BuilderTest, mandatoryEdgeProjectionAttributeAccessDoesNotWarn) {
  // Edge projections always keep _id/_from/_to.
  auto parsed =
      parseMatch("MATCH (u :vc)-[e :ec RETURN i]->(v :vc) RETURN e._from");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}

TEST_F(BuilderTest, excludedNestedEdgeProjectionAttributeAccessWarns) {
  auto parsed =
      parseMatch("MATCH (u :vc)-[e :ec RETURN i]->(v :vc) RETURN e.meta.a.b.c");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);

  auto warnings = parsed.queryContext->warnings().all();
  ASSERT_EQ(1U, warnings.size());
  EXPECT_EQ(TRI_ERROR_QUERY_MATCH_EXCLUDED_ATTRIBUTE, warnings.front().first);
  EXPECT_NE(std::string::npos, warnings.front().second.find("meta"));
  EXPECT_EQ(std::string::npos, warnings.front().second.find("meta.a"));
  EXPECT_NE(std::string::npos, warnings.front().second.find("e"));
}

TEST_F(BuilderTest, keptNestedEdgeProjectionAttributeAccessDoesNotWarn) {
  auto parsed = parseMatch(
      "MATCH (u :vc)-[e :ec RETURN meta]->(v :vc) RETURN e.meta.a.b.c");
  auto plan = instantiatePlan(parsed);
  ASSERT_NE(nullptr, plan);
  EXPECT_TRUE(parsed.queryContext->warnings().empty());
}
