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

#include "Aql/Match/FilterBuilder.h"

#include "Aql/Ast.h"
#include "Aql/AstNode.h"
#include "Aql/ExecutionNode/CalculationNode.h"
#include "Aql/ExecutionNode/FilterNode.h"
#include "Aql/ExecutionPlan.h"
#include "Aql/Expression.h"
#include "Aql/Variable.h"
#include "Basics/Exceptions.h"

#include <memory>

namespace arangodb::aql::match {
namespace {

// int directionFilterBits(EdgeDirection direction) {
//   switch (direction) {
//     case EdgeDirection::kInbound:
//       return 1;
//     case EdgeDirection::kOutbound:
//       return 2;
//     case EdgeDirection::kAny:
//       return 3;
//   }
//   THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_INTERNAL,
//                                  "invalid direction for match expression");
// }

}  // namespace

FilterBuilder::FilterBuilder(ExecutionPlan& plan, Ast* ast)
    : _plan(plan), _ast(ast) {}

AstNode* FilterBuilder::createPropertyAccess(Variable const* variable,
                                             std::string_view property) {
  char const* registered = _ast->resources().registerString(property);
  return _ast->createNodeAttributeAccess(
      _ast->createNodeReference(variable),
      std::string_view(registered, property.size()));
}

std::tuple<CalculationNode*, FilterNode*> FilterBuilder::createCalcFilter(
    AstNode* root) {
  Variable const* filterVar = _ast->variables()->createTemporaryVariable();
  CalculationNode* calc = _plan.createNode<CalculationNode>(
      &_plan, _plan.nextId(), std::make_unique<Expression>(_ast, root),
      filterVar);
  FilterNode* filter =
      _plan.createNode<FilterNode>(&_plan, _plan.nextId(), filterVar);
  filter->addDependency(calc);
  return {calc, filter};
}

std::tuple<CalculationNode*, FilterNode*> FilterBuilder::createPropertiesFilter(
    Variable const* variable, std::vector<PropertyConstraint> const& properties,
    std::optional<ExpressionRef> const& additionalFilter,
    std::unordered_map<VariableId, Variable const*> const& subst) {
  AstNode* root = nullptr;
  if (additionalFilter.has_value()) {
    root = Ast::replaceVariables(const_cast<AstNode*>(additionalFilter->node),
                                 subst);
  }

  for (auto const& property : properties) {
    auto access = createPropertyAccess(variable, property.key);
    auto value =
        Ast::replaceVariables(const_cast<AstNode*>(property.value.node), subst);
    auto operatorEq = _ast->createNodeBinaryOperator(
        NODE_TYPE_OPERATOR_BINARY_EQ, access, value);
    if (root) {
      root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_AND, root,
                                            operatorEq);
    } else {
      root = operatorEq;
    }
  }

  if (root == nullptr) {
    root = _ast->createNodeValueBool(true);
  }

  return createCalcFilter(root);
}

std::tuple<CalculationNode*, FilterNode*> FilterBuilder::createSourceEdgeFilter(
    Variable const* leftVertex, Variable const* edge, EdgeDirection direction) {
  // AstNode* root = nullptr;
  // int const bits = directionFilterBits(direction);

  // // Outbound: left._id == edge._from
  // if (bits & 2) {
  //   auto leftVertexId = createPropertyAccess(leftVertex, "_id");
  //   auto edgeFrom = createPropertyAccess(edge, "_from");
  //   root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_EQ,
  //                                         leftVertexId, edgeFrom);
  // }
  // // Inbound: left._id == edge._to
  // if (bits & 1) {
  //   auto leftVertexId = createPropertyAccess(leftVertex, "_id");
  //   auto edgeTo = createPropertyAccess(edge, "_to");
  //   auto inbound =
  //   _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_EQ,
  //                                                 leftVertexId, edgeTo);
  //   if (root) {
  //     // ANY direction: the source vertex can match either edge endpoint.
  //     root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_OR,
  //     root,
  //                                           inbound);
  //   } else {
  //     root = inbound;
  //   }
  // }
  auto const leftIdEquals = [&](std::string_view edgeAttribute) {
    return _ast->createNodeBinaryOperator(
        NODE_TYPE_OPERATOR_BINARY_EQ, createPropertyAccess(leftVertex, "_id"),
        createPropertyAccess(edge, edgeAttribute));
  };
  AstNode* root = nullptr;
  switch (direction) {
    case EdgeDirection::kOutbound:
      root = leftIdEquals("_from");
      break;
    case EdgeDirection::kInbound:
      root = leftIdEquals("_to");
      break;
    case EdgeDirection::kAny:
      root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_OR,
                                            leftIdEquals("_from"),
                                            leftIdEquals("_to"));
      break;
  }
  return createCalcFilter(root);
}

std::tuple<CalculationNode*, FilterNode*> FilterBuilder::createEdgeTargetFilter(
    Variable const* leftVertex, Variable const* edge,
    Variable const* rightVertex, EdgeDirection direction) {
  // AstNode* root = nullptr;
  // int const bits = directionFilterBits(direction);

  // // Outbound: edge._to == right._id
  // if (bits & 2) {
  //   auto rightVertexId = createPropertyAccess(rightVertex, "_id");
  //   auto edgeTo = createPropertyAccess(edge, "_to");
  //   auto outbound =
  //   _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_EQ,
  //                                                  edgeTo, rightVertexId);
  //   if ((bits & 1) == 0) {
  //     root = outbound;
  //   } else {
  //     // Any keeps the paired conjunction so endpoint orientation stays
  //     // consistent with the early source-edge filter.
  //     auto leftVertexId = createPropertyAccess(leftVertex, "_id");
  //     auto edgeFrom = createPropertyAccess(edge, "_from");
  //     auto leftMatchesFrom = _ast->createNodeBinaryOperator(
  //         NODE_TYPE_OPERATOR_BINARY_EQ, leftVertexId, edgeFrom);
  //     root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_AND,
  //                                           leftMatchesFrom, outbound);
  //   }
  // }
  // // Inbound: edge._from == right._id
  // if (bits & 1) {
  //   auto rightVertexId = createPropertyAccess(rightVertex, "_id");
  //   auto edgeFrom = createPropertyAccess(edge, "_from");
  //   auto inbound =
  //   _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_EQ,
  //                                                 edgeFrom, rightVertexId);
  //   if ((bits & 2) == 0) {
  //     root = inbound;
  //   } else {
  //     auto leftVertexId = createPropertyAccess(leftVertex, "_id");
  //     auto edgeTo = createPropertyAccess(edge, "_to");
  //     auto leftMatchesTo = _ast->createNodeBinaryOperator(
  //         NODE_TYPE_OPERATOR_BINARY_EQ, leftVertexId, edgeTo);
  //     auto andNode = _ast->createNodeBinaryOperator(
  //         NODE_TYPE_OPERATOR_BINARY_AND, leftMatchesTo, inbound);
  //     root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_OR,
  //     root,
  //                                           andNode);
  //   }
  // }
  auto edgeEquals = [&](std::string_view edgeAttribute,
                        Variable const* vertex) {
    return _ast->createNodeBinaryOperator(
        NODE_TYPE_OPERATOR_BINARY_EQ, createPropertyAccess(edge, edgeAttribute),
        createPropertyAccess(vertex, "_id"));
  };
  auto pairedEndpoints = [&](std::string_view sourceAttribute,
                             std::string_view targetAttribute) {
    return _ast->createNodeBinaryOperator(
        NODE_TYPE_OPERATOR_BINARY_AND, edgeEquals(sourceAttribute, leftVertex),
        edgeEquals(targetAttribute, rightVertex));
  };

  AstNode* root = nullptr;
  switch (direction) {
    case EdgeDirection::kOutbound:
      root = edgeEquals("_to", rightVertex);
      break;
    case EdgeDirection::kInbound:
      root = edgeEquals("_from", rightVertex);
      break;
    case EdgeDirection::kAny:
      // Pair the endpoints so orientation matches the source-edge filter.
      root = _ast->createNodeBinaryOperator(NODE_TYPE_OPERATOR_BINARY_OR,
                                            pairedEndpoints("_from", "_to"),
                                            pairedEndpoints("_to", "_from"));
      break;
  }
  return createCalcFilter(root);
}

}  // namespace arangodb::aql::match
