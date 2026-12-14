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

#include "Aql/Match/PatternTypes.h"
#include "Aql/types.h"

#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace arangodb::aql {
class Ast;
struct AstNode;
class CalculationNode;
class ExecutionPlan;
class FilterNode;
struct Variable;
}  // namespace arangodb::aql

namespace arangodb::aql::match {

/// @brief Builds MATCH property / edge-direction filter fragments.
class FilterBuilder {
 public:
  FilterBuilder(ExecutionPlan& plan, Ast* ast);

  AstNode* createPropertyAccess(Variable const* variable,
                                std::string_view property);

  std::tuple<CalculationNode*, FilterNode*> createPropertiesFilter(
      Variable const* variable,
      std::vector<PropertyConstraint> const& properties,
      std::optional<ExpressionRef> const& additionalFilter,
      std::unordered_map<VariableId, Variable const*> const& subst);

  /// @brief Filter that can be evaluated as soon as the source vertex and
  /// edge are available (before the target vertex enumeration).
  /// Outbound: left._id == edge._from
  /// Inbound:  left._id == edge._to
  /// Any:      left._id == edge._from OR left._id == edge._to
  std::tuple<CalculationNode*, FilterNode*> createSourceEdgeFilter(
      Variable const* leftVertex, Variable const* edge,
      EdgeDirection direction);

  /// @brief Filter that requires the target vertex (and for Any, also the
  /// source) to be available. Emitted after the target enumeration.
  /// Outbound: edge._to == right._id
  /// Inbound:  edge._from == right._id
  /// Any:      (left._id == edge._from AND edge._to == right._id) OR
  ///           (left._id == edge._to AND edge._from == right._id)
  std::tuple<CalculationNode*, FilterNode*> createEdgeTargetFilter(
      Variable const* leftVertex, Variable const* edge,
      Variable const* rightVertex, EdgeDirection direction);

 private:
  std::tuple<CalculationNode*, FilterNode*> createCalcFilter(AstNode* root);

  ExecutionPlan& _plan;
  Ast* _ast;
};

}  // namespace arangodb::aql::match
