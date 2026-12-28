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

#include "GraphOperations.h"

#include <velocypack/Collection.h>
#include <velocypack/Iterator.h>
#include <boost/range/join.hpp>
#include <utility>

#include "Aql/Query.h"
#include "Basics/StaticStrings.h"
#include "Graph/Graph.h"
#include "Graph/GraphManager.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Logger/LoggerStream.h"
#include "Transaction/Methods.h"
#include "Transaction/StandaloneContext.h"
#include "Utils/CollectionNameResolver.h"
#include "Utils/ExecContext.h"
#include "Utils/OperationOptions.h"
#include "Utils/SingleCollectionTransaction.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/Methods/Collections.h"
#include "VocBase/vocbase.h"

using namespace arangodb;
using namespace arangodb::graph;

Result GraphOperations::checkCanModifyGraphStructure() const {
  auto& exec = ExecContext::current();
  return exec.canUseGraph(_vocbase.name(), _graph.name(),
                          GraphAccessLevel::Modify);
}

futures::Future<OperationResult> GraphOperations::changeEdgeDefinitionForGraph(
    Graph& graph, EdgeDefinition const& newEdgeDef, bool waitForSync,
    transaction::Methods& trx) {
  OperationOptions options;
  options.waitForSync = waitForSync;

  VPackBuilder builder;
  // remove old definition, insert the new one instead
  Result res = graph.replaceEdgeDefinition(newEdgeDef);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  builder.openObject();
  graph.toPersistence(builder);
  builder.close();

  GraphManager gmngr{_vocbase, _operationOrigin};
  res = gmngr.ensureAllCollections(&_graph, waitForSync);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  // now write to database
  co_return co_await trx.updateAsync(StaticStrings::GraphsCollection,
                                     builder.slice(), options);
}

futures::Future<OperationResult> GraphOperations::eraseEdgeDefinition(
    bool waitForSync, std::string const& edgeDefinitionName,
    bool dropCollection) {
  OperationOptions options;
  options.waitForSync = waitForSync;

  // Check permission:
  auto r = checkCanModifyGraphStructure();
  if (r.fail()) {
    co_return OperationResult(r, options);
  }

  // check if edgeCollection is available
  Result res =
      internal::checkEdgeCollectionAvailability(_graph, edgeDefinitionName);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  if (dropCollection && !hasRWPermissionsFor(edgeDefinitionName)) {
    co_return OperationResult{TRI_ERROR_FORBIDDEN, options};
  }

  // remove edgeDefinition from graph config
  _graph.removeEdgeDefinition(edgeDefinitionName);

  VPackBuilder builder;
  builder.openObject();
  _graph.toPersistence(builder);
  builder.close();

  SingleCollectionTransaction trx(_ctx, StaticStrings::GraphsCollection,
                                  AccessMode::Type::WRITE);
  trx.addHint(transaction::Hints::Hint::SINGLE_OPERATION);

  res = co_await trx.beginAsync();

  if (!res.ok()) {
    res = co_await trx.finishAsync(res);
    co_return OperationResult(res, options);
  }
  OperationResult result = co_await trx.updateAsync(
      StaticStrings::GraphsCollection, builder.slice(), options);

  if (dropCollection) {
    std::unordered_set<std::string> collectionsToBeRemoved;
    GraphManager gmngr{_vocbase, _operationOrigin};

    // add the edge collection itself for removal
    gmngr.pushCollectionIfMayBeDropped(edgeDefinitionName, _graph.name(),
                                       collectionsToBeRemoved);
    for (auto const& cname : collectionsToBeRemoved) {
      std::shared_ptr<LogicalCollection> coll;
      res = methods::Collections::lookup(_vocbase, cname, coll);
      if (res.ok()) {
        TRI_ASSERT(coll);
#ifdef USE_ENTERPRISE
        {
          if (coll->type() == TRI_COL_TYPE_DOCUMENT) {
            bool initial = isUsedAsInitialCollection(cname);
            if (initial) {
              co_return OperationResult(TRI_ERROR_GRAPH_COLLECTION_IS_INITIAL,
                                        options);
            }
          }
        }
#endif
        CollectionDropOptions dropOptions{.allowDropGraphCollection = true};
        res = methods::Collections::drop(*coll, dropOptions);
        if (res.fail()) {
          res = co_await trx.finishAsync(result.result);
          co_return OperationResult(res, options);
        }
      } else {
        res = co_await trx.finishAsync(result.result);
        co_return OperationResult(res, options);
      }
    }
  }

  res = co_await trx.finishAsync(result.result);

  if (result.ok() && res.fail()) {
    co_return OperationResult(res, options);
  }

  co_return result;
}

futures::Future<OperationResult> GraphOperations::editEdgeDefinition(
    VPackSlice edgeDefinitionSlice, VPackSlice definitionOptions,
    bool waitForSync, std::string const& edgeDefinitionName) {
  TRI_ASSERT(definitionOptions.isObject());
  OperationOptions options;

  // Check permission:
  auto r = checkCanModifyGraphStructure();
  if (r.fail()) {
    co_return OperationResult(r, options);
  }

  auto maybeEdgeDef = EdgeDefinition::createFromVelocypack(edgeDefinitionSlice);
  if (!maybeEdgeDef) {
    co_return OperationResult{std::move(maybeEdgeDef).result(), options};
  }
  EdgeDefinition const& edgeDefinition = maybeEdgeDef.get();

  // check if edgeCollection is available
  Result res =
      internal::checkEdgeCollectionAvailability(_graph, edgeDefinitionName);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  Result permRes = checkEdgeDefinitionPermissions(edgeDefinition);
  if (permRes.fail()) {
    co_return OperationResult{
        permRes,
        options,
    };
  }

  auto satData = definitionOptions.get(StaticStrings::GraphSatellites);
  if (satData.isArray()) {
    auto res = _graph.addSatellites(satData);
    if (res.fail()) {
      // Handles invalid Slice Content
      co_return OperationResult{std::move(res), options};
    }
  }

  GraphManager gmngr{_vocbase, _operationOrigin};
  res = gmngr.findOrCreateCollectionsByEdgeDefinition(_graph, edgeDefinition,
                                                      waitForSync);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  if (!_graph.hasEdgeCollection(edgeDefinition.getName())) {
    co_return OperationResult(TRI_ERROR_GRAPH_EDGE_COLLECTION_NOT_USED,
                              options);
  }

  // change definition for ALL graphs
  VPackBuilder graphsBuilder;
  gmngr.readGraphs(graphsBuilder);
  VPackSlice graphs = graphsBuilder.slice();

  if (!graphs.get("graphs").isArray()) {
    co_return OperationResult{TRI_ERROR_GRAPH_INTERNAL_DATA_CORRUPT, options};
  }

  SingleCollectionTransaction trx(_ctx, StaticStrings::GraphsCollection,
                                  AccessMode::Type::WRITE);

  res = co_await trx.beginAsync();

  if (!res.ok()) {
    co_return OperationResult(res, options);
  }

  for (auto singleGraph : VPackArrayIterator(graphs.get("graphs"))) {
    std::unique_ptr<Graph> graph =
        Graph::fromPersistence(_vocbase, singleGraph.resolveExternals());
    if (graph->hasEdgeCollection(edgeDefinition.getName())) {
      // only try to modify the edgeDefinition if it's available.
      OperationResult result = co_await changeEdgeDefinitionForGraph(
          *(graph.get()), edgeDefinition, waitForSync, trx);
      if (result.fail()) {
        co_return result;
      }
    }
  }

  res = co_await trx.finishAsync(TRI_ERROR_NO_ERROR);
  co_return OperationResult(res, options);
}

futures::Future<OperationResult> GraphOperations::addOrphanCollection(
    VPackSlice document, bool waitForSync, bool createCollection) {
  GraphManager gmngr{_vocbase, _operationOrigin};
  std::string collectionName = document.get("collection").copyString();

  std::shared_ptr<LogicalCollection> def;

  OperationOptions options;
  options.waitForSync = waitForSync;

  // Check permission:
  auto r = checkCanModifyGraphStructure();
  if (r.fail()) {
    co_return OperationResult(r, options);
  }

  OperationResult result(Result(), options);

  VPackSlice editOptions = document.get(StaticStrings::GraphOptions);
  if (editOptions.isObject()) {
    editOptions = editOptions.get(StaticStrings::GraphSatellites);
    if (editOptions.isArray()) {
      auto res = _graph.addSatellites(editOptions);
      if (res.fail()) {
        co_return OperationResult(std::move(res), options);
      }
    }
  }

  if (_graph.hasVertexCollection(collectionName)) {
    if (_graph.hasOrphanCollection(collectionName)) {
      co_return OperationResult(TRI_ERROR_GRAPH_COLLECTION_USED_IN_ORPHANS,
                                options);
    }
    co_return OperationResult(
        Result(TRI_ERROR_GRAPH_COLLECTION_USED_IN_EDGE_DEF,
               collectionName + " " +
                   std::string{TRI_errno_string(
                       TRI_ERROR_GRAPH_COLLECTION_USED_IN_EDGE_DEF)}),
        options);
  }

  // add orphan collection to graph
  _graph.addOrphanCollection(std::string(collectionName));

  def = GraphManager::getCollectionByName(_vocbase, collectionName);
  Result res;

  if (def == nullptr) {
    if (createCollection) {
      // ensure that all collections are available
      res = gmngr.ensureAllCollections(&_graph, waitForSync);

      if (res.fail()) {
        co_return OperationResult{std::move(res), options};
      }
    } else {
      co_return OperationResult(
          Result(TRI_ERROR_GRAPH_VERTEX_COL_DOES_NOT_EXIST,
                 collectionName + " " +
                     std::string{TRI_errno_string(
                         TRI_ERROR_GRAPH_VERTEX_COL_DOES_NOT_EXIST)}),
          options);
    }
  } else {
    // Hint: Now needed because of the initial property
    res = gmngr.ensureAllCollections(&_graph, waitForSync);
    if (res.fail()) {
      co_return OperationResult{std::move(res), options};
    }

    if (def->type() != TRI_COL_TYPE_DOCUMENT) {
      co_return OperationResult(TRI_ERROR_GRAPH_WRONG_COLLECTION_TYPE_VERTEX,
                                options);
    }
    // TODO: Check if this is now actually duplicate.
    // The ensureAllCollections above fouls handle the validation, or should not
    // be called if invalid, as it has side-effects.
    CollectionNameResolver resolver(_vocbase);
    auto getLeaderName = [&](LogicalCollection const& col) -> std::string {
      auto const& distLike = col.distributeShardsLike();
      if (distLike.empty()) {
        return col.name();
      }
      return resolver.getCollectionNameCluster(
          DataSourceId{basics::StringUtils::uint64(distLike)});
    };

    auto [leading, unused] =
        _graph.getLeadingCollection({}, {}, {}, nullptr, getLeaderName);
    res = _graph.validateCollection(*(def.get()), leading, getLeaderName);
    if (res.fail()) {
      co_return OperationResult{std::move(res), options};
    }
  }

  VPackBuilder builder;
  builder.openObject();
  _graph.toPersistence(builder);
  builder.close();

  SingleCollectionTransaction trx(_ctx, StaticStrings::GraphsCollection,
                                  AccessMode::Type::WRITE);

  res = co_await trx.beginAsync();

  if (!res.ok()) {
    co_return OperationResult(res, options);
  }

  result = co_await trx.updateAsync(StaticStrings::GraphsCollection,
                                    builder.slice(), options);

  res = co_await trx.finishAsync(result.result);
  if (result.ok() && res.fail()) {
    co_return OperationResult(res, options);
  }
  co_return result;
}

futures::Future<OperationResult> GraphOperations::eraseOrphanCollection(
    bool waitForSync, std::string const& collectionName, bool dropCollection) {
  OperationOptions options;
#ifdef USE_ENTERPRISE
  {
    if (dropCollection) {
      bool initial = isUsedAsInitialCollection(collectionName);
      if (initial) {
        co_return OperationResult(TRI_ERROR_GRAPH_COLLECTION_IS_INITIAL,
                                  options);
      }
    }
  }
#endif

  // check if collection exists within the orphan collections
  bool found = false;
  for (auto const& oName : _graph.orphanCollections()) {
    if (oName == collectionName) {
      found = true;
      break;
    }
  }
  if (!found) {
    co_return OperationResult(TRI_ERROR_GRAPH_NOT_IN_ORPHAN_COLLECTION,
                              options);
  }

  // check if collection exists in the database
  bool collectionExists = true;
  Result res = internal::checkVertexCollectionAvailability(_vocbase, _graph,
                                                           collectionName);
  if (res.fail()) {
    if (res.is(TRI_ERROR_GRAPH_VERTEX_COL_DOES_NOT_EXIST)) {
      // in this case, we are allowed just to drop it out of the definition
      collectionExists = false;
    } else {
      co_return OperationResult(res, options);
    }
  }

  if (collectionExists && !hasRWPermissionsFor(collectionName)) {
    co_return OperationResult{TRI_ERROR_FORBIDDEN, options};
  }

  // Check permission:
  auto r = checkCanModifyGraphStructure();
  if (r.fail()) {
    co_return OperationResult(r, options);
  }

  res = _graph.removeOrphanCollection(collectionName);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  VPackBuilder builder;
  builder.openObject();
  _graph.toPersistence(builder);
  builder.close();

  OperationResult result(Result(), options);
  {
    SingleCollectionTransaction trx(_ctx, StaticStrings::GraphsCollection,
                                    AccessMode::Type::WRITE);
    trx.addHint(transaction::Hints::Hint::SINGLE_OPERATION);

    res = co_await trx.beginAsync();

    if (!res.ok()) {
      co_return OperationResult(res, options);
    }
    OperationOptions options;
    options.waitForSync = waitForSync;

    result = co_await trx.updateAsync(StaticStrings::GraphsCollection,
                                      builder.slice(), options);
    res = co_await trx.finishAsync(result.result);
  }

  if (dropCollection && collectionExists) {
    std::unordered_set<std::string> collectionsToBeRemoved;
    GraphManager gmngr{_vocbase, _operationOrigin};
    res = gmngr.pushCollectionIfMayBeDropped(collectionName, "",
                                             collectionsToBeRemoved);

    if (res.fail()) {
      co_return OperationResult(res, options);
    }

    for (auto const& cname : collectionsToBeRemoved) {
      std::shared_ptr<LogicalCollection> coll;
      res = methods::Collections::lookup(_vocbase, cname, coll);
      if (res.ok()) {
        TRI_ASSERT(coll);
        CollectionDropOptions dropOptions{.allowDropGraphCollection = true};
        res = methods::Collections::drop(*coll, dropOptions);
      }
      if (res.fail()) {
        co_return OperationResult(res, options);
      }
    }
  }

  if (result.ok() && res.fail()) {
    co_return OperationResult(res, options);
  }

  co_return result;
}

futures::Future<OperationResult> GraphOperations::addEdgeDefinition(
    VPackSlice edgeDefinitionSlice, VPackSlice definitionOptions,
    bool waitForSync) {
  TRI_ASSERT(definitionOptions.isObject());
  OperationOptions options;

  // Check permission:
  auto r = checkCanModifyGraphStructure();
  if (r.fail()) {
    co_return OperationResult(r, options);
  }

  ResultT<EdgeDefinition const*> defRes =
      _graph.addEdgeDefinition(edgeDefinitionSlice);
  if (defRes.fail()) {
    co_return OperationResult(std::move(defRes).result(), options);
  }
  // Guaranteed to be non nullptr
  TRI_ASSERT(defRes.get() != nullptr);

  // ... in different graph
  GraphManager gmngr{_vocbase, _operationOrigin};

  Result res =
      gmngr.checkForEdgeDefinitionConflicts(*(defRes.get()), _graph.name());
  if (res.fail()) {
    // If this fails we will not persist.
    co_return OperationResult(res, options);
  }

  auto satData = definitionOptions.get(StaticStrings::GraphSatellites);
  if (satData.isArray()) {
    auto res = _graph.addSatellites(satData);
    if (res.fail()) {
      // Handles invalid Slice Content
      co_return OperationResult{std::move(res), options};
    }
  }

  res = gmngr.ensureAllCollections(&_graph, waitForSync);

  if (res.fail()) {
    co_return OperationResult{std::move(res), options};
  }

  // finally save the graph
  co_return gmngr.storeGraph(_graph, waitForSync, true);
}

bool GraphOperations::collectionExists(std::string const& collection) const {
  GraphManager gmngr{_vocbase, _operationOrigin};
  return gmngr.collectionExists(collection);
}

bool GraphOperations::hasRWPermissionsFor(std::string const& collection) const {
  return hasPermissionsFor(collection, AccessLevel::WriteMeta);
}

bool GraphOperations::hasPermissionsFor(std::string const& collection,
                                        AccessLevel level) const {
  std::string const& databaseName = _vocbase.name();

  std::stringstream stringstream;
  stringstream << "When checking " << to_string(level) << " permissions for "
               << databaseName << "." << collection << ": ";
  std::string const logprefix = stringstream.str();

  ExecContext const& execContext = ExecContext::current();
  if (execContext.canUseCollection(databaseName, collection, level).ok()) {
    return true;
  }

  LOG_TOPIC("ef8d1", DEBUG, Logger::GRAPHS)
      << logprefix << "Not allowed (missing data access to _graphs).";
  return false;
}

Result GraphOperations::checkEdgeDefinitionPermissions(
    EdgeDefinition const& edgeDefinition) const {
  std::string const& databaseName = _vocbase.name();

  std::stringstream stringstream;
  stringstream << "When checking permissions for edge definition `"
               << edgeDefinition.getName() << "` of graph `" << databaseName
               << "." << _graph.name() << "`: ";
  std::string const logprefix = stringstream.str();

  // collect all used collections in one container
  std::set<std::string> graphCollections;
  setUnion(graphCollections, edgeDefinition.getFrom());
  setUnion(graphCollections, edgeDefinition.getTo());
  graphCollections.emplace(edgeDefinition.getName());

  // TODO Consolidate the subsequent permission checks: We don't want
  //      to make dozens of separate calls (and possibly HTTP requests
  //      with RBAC).
  auto const& execContext = ExecContext::current();
  Result canUseDatabaseRW =
      execContext.canUseDatabase(databaseName, DatabaseAccessLevel::Write);
  for (auto const& col : graphCollections) {
    // We need RO on all collections. And, in case any collection does not
    // exist, we need RW on the database.
    if (auto r =
            execContext.canUseCollection(databaseName, col, AccessLevel::Read);
        r.fail()) {
      LOG_TOPIC("e8a53", DEBUG, Logger::GRAPHS)
          << logprefix << "No read access to " << databaseName << "." << col;
      return r;
    }
    if (!collectionExists(col) && canUseDatabaseRW.fail()) {
      LOG_TOPIC("2bcf2", DEBUG, Logger::GRAPHS)
          << logprefix << "Creation of " << databaseName << "." << col
          << " is not allowed.";
      return canUseDatabaseRW;
    }
  }

  return TRI_ERROR_NO_ERROR;
}
