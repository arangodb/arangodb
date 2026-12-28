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

#include "Aql/Query.h"
#include "Graph/Graph.h"
#include "Utils/OperationResult.h"

namespace arangodb {

namespace transaction {
class Methods;
}
class RevisionId;
namespace graph {

// TODO rename to GraphMethods
class GraphOperations {
  Graph& _graph;
  Database& _vocbase;
  transaction::OperationOrigin _operationOrigin;
  std::shared_ptr<transaction::Context> _ctx;

 public:
  GraphOperations() = delete;
  GraphOperations(Graph& graph_, Database& vocbase,
                  transaction::OperationOrigin operationOrigin,
                  std::shared_ptr<transaction::Context> ctx)
      : _graph(graph_),
        _vocbase(vocbase),
        _operationOrigin(operationOrigin),
        _ctx(std::move(ctx)) {
    ADB_PROD_ASSERT(_ctx != nullptr);
  }

  ////////////////////////////////////////////////////////////////////////////////
  /// @brief add an orphan to collection to an existing graph
  ////////////////////////////////////////////////////////////////////////////////
  futures::Future<OperationResult> addOrphanCollection(VPackSlice document,
                                                       bool waitForSync,
                                                       bool createCollection);

  ////////////////////////////////////////////////////////////////////////////////
  /// @brief remove an orphan collection from an existing graph
  ////////////////////////////////////////////////////////////////////////////////
  futures::Future<OperationResult> eraseOrphanCollection(
      bool waitForSync, std::string const& collectionName, bool dropCollection);

  ////////////////////////////////////////////////////////////////////////////////
  /// @brief create a new edge definition in an existing graph
  ////////////////////////////////////////////////////////////////////////////////
  futures::Future<OperationResult> addEdgeDefinition(VPackSlice edgeDefinition,
                                                     VPackSlice options,
                                                     bool waitForSync);

  ////////////////////////////////////////////////////////////////////////////////
  /// @brief remove an edge definition from an existing graph
  ////////////////////////////////////////////////////////////////////////////////
  futures::Future<OperationResult> eraseEdgeDefinition(
      bool waitForSync, std::string const& edgeDefinitionName,
      bool dropCollection);

  ////////////////////////////////////////////////////////////////////////////////
  /// @brief create edge definition in an existing graph
  ////////////////////////////////////////////////////////////////////////////////
  futures::Future<OperationResult> editEdgeDefinition(
      VPackSlice edgeDefinitionSlice, VPackSlice options, bool waitForSync,
      std::string const& edgeDefinitionName);

 private:
  ////////////////////////////////////////////////////////////////////////////////
  /// @brief change the edge definition for a specified graph
  /// if the graph doesn't already contain a definition for the same edge
  /// collection, this does nothing and returns success.
  ////////////////////////////////////////////////////////////////////////////////
  futures::Future<OperationResult> changeEdgeDefinitionForGraph(
      Graph& graph, EdgeDefinition const& edgeDefinition, bool waitForSync,
      transaction::Methods& trx);

  /// @brief Checks if the user is authorized to manipulate the graph
  /// structure.
  Result checkCanModifyGraphStructure() const;

  bool hasRWPermissionsFor(std::string const& collection) const;
  bool hasPermissionsFor(std::string const& collection,
                         CollectionAccessLevel level) const;

  Result checkEdgeDefinitionPermissions(
      EdgeDefinition const& edgeDefinition) const;

  bool collectionExists(std::string const& collection) const;

#ifdef USE_ENTERPRISE
  bool isUsedAsInitialCollection(std::string const& collectionName);
#endif
};
}  // namespace graph
}  // namespace arangodb
