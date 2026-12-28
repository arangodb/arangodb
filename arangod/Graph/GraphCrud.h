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
/// @author Tobias Gödderz
////////////////////////////////////////////////////////////////////////////////

#pragma once

#include "Assertions/ProdAssert.h"
#include "Futures/Future.h"
#include "Transaction/OperationOrigin.h"

#include <velocypack/Slice.h>

#include <optional>
#include <string>
#include <memory>
#include <unordered_set>

namespace arangodb {
class RevisionId;
struct OperationResult;
namespace transaction {
class Context;
class Methods;
}  // namespace transaction
struct Database;
}  // namespace arangodb
namespace arangodb::graph {
class Graph;

class GraphCrud {
  Graph& _graph;
  Database& _vocbase;
  transaction::OperationOrigin _operationOrigin;
  std::shared_ptr<transaction::Context> _ctx;

 public:
  GraphCrud(Graph& graph, Database& database,
            transaction::OperationOrigin operationOrigin,
            std::shared_ptr<transaction::Context> ctx)
      : _graph(graph),
        _vocbase(database),
        _operationOrigin(operationOrigin),
        _ctx(std::move(ctx)) {
    ADB_PROD_ASSERT(_ctx != nullptr);
  }

  /// @brief Get a single vertex document from collection, optionally check
  /// rev The return value is as follows: If trx.begin fails, the outer
  /// ResultT will contain this error Result. Otherwise, the results of both
  /// (trx.document(), trx.finish()) are returned as a pair. This is because
  /// in case of a precondition error during trx.document(), the
  /// OperationResult may still be needed.
  futures::Future<OperationResult> getVertex(std::string const& collectionName,
                                             std::string const& key,
                                             std::optional<RevisionId> rev);

  /// @brief Get a single edge document from definitionName.
  /// Similar to getVertex().
  futures::Future<OperationResult> getEdge(std::string const& definitionName,
                                           std::string const& key,
                                           std::optional<RevisionId> rev);

  /// @brief Remove a single edge document from definitionName.
  futures::Future<OperationResult> removeEdge(std::string const& definitionName,
                                              std::string const& key,
                                              std::optional<RevisionId> rev,
                                              bool waitForSync, bool returnOld);

  /// @brief Remove a vertex and all incident edges in the graph
  futures::Future<OperationResult> removeVertex(
      std::string const& collectionName, std::string const& key,
      std::optional<RevisionId> rev, bool waitForSync, bool returnOld);

  futures::Future<OperationResult> updateEdge(std::string const& definitionName,
                                              std::string const& key,
                                              VPackSlice document,
                                              std::optional<RevisionId> rev,
                                              bool waitForSync, bool returnOld,
                                              bool returnNew, bool keepNull);

  futures::Future<OperationResult> replaceEdge(
      std::string const& definitionName, std::string const& key,
      VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
      bool returnOld, bool returnNew, bool keepNull);

  futures::Future<OperationResult> createEdge(std::string const& definitionName,
                                              VPackSlice document,
                                              bool waitForSync, bool returnNew);

  futures::Future<OperationResult> updateVertex(
      std::string const& collectionName, std::string const& key,
      VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
      bool returnOld, bool returnNew, bool keepNull);

  futures::Future<OperationResult> replaceVertex(
      std::string const& collectionName, std::string const& key,
      VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
      bool returnOld, bool returnNew, bool keepNull);

  futures::Future<OperationResult> createVertex(
      std::string const& collectionName, VPackSlice document, bool waitForSync,
      bool returnNew);

 private:
  futures::Future<OperationResult> getDocument(
      std::string const& collectionName, std::string const& key,
      std::optional<RevisionId> rev);

  static futures::Future<OperationResult> modifyDocument(
      std::string const& collectionName, std::string const& key,
      VPackSlice document, bool isPatch, std::optional<RevisionId> rev,
      bool waitForSync, bool returnOld, bool returnNew, bool keepNull,
      transaction::Methods& trx);

  static futures::Future<OperationResult> createDocument(
      transaction::Methods* trx, std::string const& collectionName,
      VPackSlice document, bool waitForSync, bool returnNew);

  // @brief This function is a helper function which is setting up a
  // transaction and calls validateEdgeVertices and validateEdgeContent
  // methods.
  futures::Future<
      std::pair<OperationResult, std::unique_ptr<transaction::Methods>>>
  validateEdge(std::string const& definitionName, const VPackSlice& document,
               bool waitForSync, bool isUpdate);

  // @brief This function is checking whether the given _from and _to vertex
  // documents are available or not
  OperationResult validateEdgeVertices(std::string const& fromCollectionName,
                                       std::string const& fromCollectionKey,
                                       std::string const& toCollectionName,
                                       std::string const& toCollectionKey,
                                       transaction::Methods& trx);

  // @brief This function is checking whether the given document defines _from
  // and _to attributes or not and checks if they are correct or invalid if
  // they are available.
  std::pair<OperationResult, bool> validateEdgeContent(
      const VPackSlice& document, std::string& fromCollectionName,
      std::string& fromCollectionKey, std::string& toCollectionName,
      std::string& toCollectionKey, bool isUpdate);

  /// @brief Remove an edge or vertex and all incident edges in the graph
  futures::Future<OperationResult> removeEdgeOrVertex(
      std::string const& collectionName, std::string const& key,
      std::optional<RevisionId> rev, bool waitForSync, bool returnOld);

  void checkForUsedEdgeCollections(
      const Graph& graph, std::string const& collectionName,
      std::unordered_set<std::string>& possibleEdgeCollections);
};

}  // namespace arangodb::graph