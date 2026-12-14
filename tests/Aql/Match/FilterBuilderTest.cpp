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

#include "gtest/gtest.h"

#include "Aql/Ast.h"
#include "Aql/AstNode.h"
#include "Aql/ExecutionNode/CalculationNode.h"
#include "Aql/ExecutionNode/FilterNode.h"
#include "Aql/ExecutionPlan.h"
#include "Aql/Expression.h"
#include "Aql/Match/FilterBuilder.h"
#include "Aql/Query.h"
#include "Aql/Variable.h"
#include "Mocks/Servers.h"

#include <unordered_map>

using namespace arangodb::aql;
using namespace arangodb::aql::match;

namespace {

class FilterBuilderTest : public ::testing::Test {
 protected:
  arangodb::tests::mocks::MockAqlServer server;
  std::shared_ptr<Query> query{server.createFakeQuery()};
  Ast ast{*query};
  ExecutionPlan plan{&ast, false};
  FilterBuilder filters{plan, &ast};
};

AstNode const* exprRoot(CalculationNode const* calc) {
  return calc->expression()->node();
}

bool mentionsAttr(AstNode const* node, std::string_view attr) {
  if (node == nullptr) {
    return false;
  }
  if (node->type == NODE_TYPE_ATTRIBUTE_ACCESS &&
      node->getStringView() == attr) {
    return true;
  }
  for (size_t i = 0; i < node->numMembers(); ++i) {
    if (mentionsAttr(node->getMemberUnchecked(i), attr)) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST_F(FilterBuilderTest, createPropertyAccessBuildsAttributeAccess) {
  Variable const* v = ast.variables()->createTemporaryVariable();
  AstNode* access = filters.createPropertyAccess(v, "_id");
  ASSERT_NE(nullptr, access);
  EXPECT_EQ(NODE_TYPE_ATTRIBUTE_ACCESS, access->type);
  EXPECT_EQ("_id", access->getStringView());
}

TEST_F(FilterBuilderTest, createPropertiesFilterEmptyIsTrue) {
  Variable const* v = ast.variables()->createTemporaryVariable();
  std::unordered_map<VariableId, Variable const*> subst;
  auto [calc, filter] =
      filters.createPropertiesFilter(v, {}, std::nullopt, subst);
  ASSERT_NE(nullptr, calc);
  ASSERT_NE(nullptr, filter);
  ASSERT_NE(nullptr, calc->expression());
  ASSERT_NE(nullptr, calc->expression()->node());
  EXPECT_EQ(NODE_TYPE_VALUE, calc->expression()->node()->type);
  EXPECT_TRUE(calc->expression()->node()->isTrue());
}

TEST_F(FilterBuilderTest, createPropertiesFilterEqualsProperty) {
  Variable const* v = ast.variables()->createTemporaryVariable();
  auto* value = ast.createNodeValueString("alice", 5);
  std::vector<PropertyConstraint> properties{{"name", ExpressionRef{value}}};
  std::unordered_map<VariableId, Variable const*> subst;
  auto [calc, filter] =
      filters.createPropertiesFilter(v, properties, std::nullopt, subst);
  ASSERT_NE(nullptr, calc->expression()->node());
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, calc->expression()->node()->type);
}

TEST_F(FilterBuilderTest, createSourceEdgeFilterOutboundIsEq) {
  Variable const* left = ast.variables()->createTemporaryVariable();
  Variable const* edge = ast.variables()->createTemporaryVariable();
  auto [calc, filter] =
      filters.createSourceEdgeFilter(left, edge, EdgeDirection::kOutbound);
  AstNode const* expr = exprRoot(calc);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, expr->type);
  EXPECT_TRUE(mentionsAttr(expr, "_from"));
  EXPECT_FALSE(mentionsAttr(expr, "_to"));
}

TEST_F(FilterBuilderTest, createSourceEdgeFilterInboundIsEq) {
  Variable const* left = ast.variables()->createTemporaryVariable();
  Variable const* edge = ast.variables()->createTemporaryVariable();
  auto [calc, filter] =
      filters.createSourceEdgeFilter(left, edge, EdgeDirection::kInbound);
  AstNode const* expr = exprRoot(calc);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, expr->type);
  EXPECT_TRUE(mentionsAttr(expr, "_to"));
  EXPECT_FALSE(mentionsAttr(expr, "_from"));
}

TEST_F(FilterBuilderTest, createSourceEdgeFilterAnyIsOr) {
  Variable const* left = ast.variables()->createTemporaryVariable();
  Variable const* edge = ast.variables()->createTemporaryVariable();
  auto [calc, filter] =
      filters.createSourceEdgeFilter(left, edge, EdgeDirection::kAny);
  AstNode const* expr = exprRoot(calc);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_OR, expr->type);
  EXPECT_TRUE(mentionsAttr(expr, "_from"));
  EXPECT_TRUE(mentionsAttr(expr, "_to"));
}

TEST_F(FilterBuilderTest, createEdgeTargetFilterOutboundIsEq) {
  Variable const* left = ast.variables()->createTemporaryVariable();
  Variable const* edge = ast.variables()->createTemporaryVariable();
  Variable const* right = ast.variables()->createTemporaryVariable();
  auto [calc, filter] = filters.createEdgeTargetFilter(
      left, edge, right, EdgeDirection::kOutbound);
  AstNode const* expr = exprRoot(calc);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, expr->type);
  EXPECT_TRUE(mentionsAttr(expr, "_to"));
  EXPECT_FALSE(mentionsAttr(expr, "_from"));
}

TEST_F(FilterBuilderTest, createEdgeTargetFilterInboundIsEq) {
  Variable const* left = ast.variables()->createTemporaryVariable();
  Variable const* edge = ast.variables()->createTemporaryVariable();
  Variable const* right = ast.variables()->createTemporaryVariable();
  auto [calc, filter] = filters.createEdgeTargetFilter(left, edge, right,
                                                       EdgeDirection::kInbound);
  AstNode const* expr = exprRoot(calc);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_EQ, expr->type);
  EXPECT_TRUE(mentionsAttr(expr, "_from"));
  EXPECT_FALSE(mentionsAttr(expr, "_to"));
}

TEST_F(FilterBuilderTest, createEdgeTargetFilterAnyIsOr) {
  Variable const* left = ast.variables()->createTemporaryVariable();
  Variable const* edge = ast.variables()->createTemporaryVariable();
  Variable const* right = ast.variables()->createTemporaryVariable();
  auto [calc, filter] =
      filters.createEdgeTargetFilter(left, edge, right, EdgeDirection::kAny);
  AstNode const* expr = exprRoot(calc);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_OR, expr->type);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_AND, expr->getMember(0)->type);
  EXPECT_EQ(NODE_TYPE_OPERATOR_BINARY_AND, expr->getMember(1)->type);
  EXPECT_TRUE(mentionsAttr(expr, "_from"));
  EXPECT_TRUE(mentionsAttr(expr, "_to"));
}
