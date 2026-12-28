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

#include "GraphCrud.h"

#include "GraphManager.h"
#include "Transaction/Methods.h"
#include "Utils/CollectionNameResolver.h"
#include "Utils/SingleCollectionTransaction.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/vocbase.h"
#include "VocBase/Identifiers/RevisionId.h"

using namespace arangodb;
using namespace arangodb::graph;

namespace {

/// @brief creates a vpack { _key: key } or { _key: key, _rev: rev }
/// (depending on whether rev is set)
std::shared_ptr<velocypack::Buffer<uint8_t>> _getSearchSlice(
    std::string const& key, std::optional<RevisionId>& rev) {
  VPackBuilder builder;
  {
    VPackObjectBuilder guard(&builder);
    builder.add(StaticStrings::KeyString, VPackValue(key));
    if (rev) {
      builder.add(StaticStrings::RevString, VPackValue(rev.value().toString()));
    }
  }

  return builder.steal();
}
}  // namespace

futures::Future<OperationResult> GraphCrud::getVertex(
    std::string const& collectionName, std::string const& key,
    std::optional<RevisionId> rev) {
  // check if the vertex collection is part of the graph
  Result checkVertexRes = internal::checkVertexCollectionAvailability(
      _vocbase, _graph, collectionName);
  if (checkVertexRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkVertexRes, options);
  }
  co_return co_await getDocument(collectionName, key, std::move(rev));
}

futures::Future<OperationResult> GraphCrud::getEdge(
    std::string const& definitionName, std::string const& key,
    std::optional<RevisionId> rev) {
  // check if the edge collection is part of the graph
  Result checkEdgeRes =
      internal::checkEdgeCollectionAvailability(_graph, definitionName);
  if (checkEdgeRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkEdgeRes, options);
  }
  co_return co_await getDocument(definitionName, key, std::move(rev));
}

futures::Future<OperationResult> GraphCrud::removeEdge(
    std::string const& definitionName, std::string const& key,
    std::optional<RevisionId> rev, bool waitForSync, bool returnOld) {
  // check if the edge collection is part of the graph
  Result checkEdgeRes =
      internal::checkEdgeCollectionAvailability(_graph, definitionName);
  if (checkEdgeRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkEdgeRes, options);
  }

  co_return co_await removeEdgeOrVertex(definitionName, key, rev, waitForSync,
                                        returnOld);
}

futures::Future<OperationResult> GraphCrud::updateEdge(
    std::string const& definitionName, std::string const& key,
    VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
    bool returnOld, bool returnNew, bool keepNull) {
  // check if the edge collection is part of the graph
  Result checkEdgeRes =
      internal::checkEdgeCollectionAvailability(_graph, definitionName);
  if (checkEdgeRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkEdgeRes, options);
  }

  auto [res, trx] =
      co_await validateEdge(definitionName, document, waitForSync, true);
  if (res.fail()) {
    // cppcheck-suppress returnStdMoveLocal
    co_return std::move(res);
  }
  TRI_ASSERT(trx != nullptr);

  co_return co_await modifyDocument(definitionName, key, document, true,
                                    std::move(rev), waitForSync, returnOld,
                                    returnNew, keepNull, *trx.get());
}

futures::Future<OperationResult> GraphCrud::replaceEdge(
    std::string const& definitionName, std::string const& key,
    VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
    bool returnOld, bool returnNew, bool keepNull) {
  // check if the edge collection is part of the graph
  Result checkEdgeRes =
      internal::checkEdgeCollectionAvailability(_graph, definitionName);
  if (checkEdgeRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkEdgeRes, options);
  }

  auto [res, trx] =
      co_await validateEdge(definitionName, document, waitForSync, false);
  if (res.fail()) {
    // cppcheck-suppress returnStdMoveLocal
    co_return std::move(res);
  }
  TRI_ASSERT(trx != nullptr);

  co_return co_await modifyDocument(definitionName, key, document, false,
                                    std::move(rev), waitForSync, returnOld,
                                    returnNew, keepNull, *trx.get());
}

futures::Future<OperationResult> GraphCrud::createEdge(
    std::string const& definitionName, VPackSlice document, bool waitForSync,
    bool returnNew) {
  // check if edgeCollection is available in the graph definition
  Result checkEdgeRes =
      internal::checkEdgeCollectionAvailability(_graph, definitionName);
  if (checkEdgeRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkEdgeRes, options);
  }

  auto [res, trx] =
      co_await validateEdge(definitionName, document, waitForSync, false);
  if (res.fail()) {
    // cppcheck-suppress returnStdMoveLocal
    co_return std::move(res);
  }
  TRI_ASSERT(trx != nullptr);

  co_return co_await createDocument(&(*trx.get()), definitionName, document,
                                    waitForSync, returnNew);
}

futures::Future<OperationResult> GraphCrud::updateVertex(
    std::string const& collectionName, std::string const& key,
    VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
    bool returnOld, bool returnNew, bool keepNull) {
  // check if the vertex collection is part of the graph
  Result checkVertexRes = internal::checkVertexCollectionAvailability(
      _vocbase, _graph, collectionName);
  if (checkVertexRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkVertexRes, options);
  }

  std::vector<std::string> writeCollections;
  writeCollections.emplace_back(collectionName);

  transaction::Options trxOptions;
  trxOptions.waitForSync = waitForSync;
  transaction::Methods trx(_ctx, {}, writeCollections, {}, trxOptions);

  Result tRes = co_await trx.beginAsync();

  if (!tRes.ok()) {
    OperationOptions options;
    co_return OperationResult(tRes, options);
  }
  co_return co_await modifyDocument(collectionName, key, document, true,
                                    std::move(rev), waitForSync, returnOld,
                                    returnNew, keepNull, trx);
}

futures::Future<OperationResult> GraphCrud::replaceVertex(
    std::string const& collectionName, std::string const& key,
    VPackSlice document, std::optional<RevisionId> rev, bool waitForSync,
    bool returnOld, bool returnNew, bool keepNull) {
  // check if the vertex collection is part of the graph
  Result checkVertexRes = internal::checkVertexCollectionAvailability(
      _vocbase, _graph, collectionName);
  if (checkVertexRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkVertexRes, options);
  }

  std::vector<std::string> writeCollections;
  writeCollections.emplace_back(collectionName);

  transaction::Options trxOptions;
  trxOptions.waitForSync = waitForSync;
  transaction::Methods trx(_ctx, {}, writeCollections, {}, trxOptions);

  Result tRes = co_await trx.beginAsync();

  if (!tRes.ok()) {
    OperationOptions options;
    co_return OperationResult(tRes, options);
  }
  co_return co_await modifyDocument(collectionName, key, document, false,
                                    std::move(rev), waitForSync, returnOld,
                                    returnNew, keepNull, trx);
}

futures::Future<OperationResult> GraphCrud::createVertex(
    std::string const& collectionName, VPackSlice document, bool waitForSync,
    bool returnNew) {
  // check if the vertex collection is part of the graph
  Result checkVertexRes = internal::checkVertexCollectionAvailability(
      _vocbase, _graph, collectionName);
  if (checkVertexRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkVertexRes, options);
  }

  transaction::Options trxOptions;

  std::vector<std::string> writeCollections;
  writeCollections.emplace_back(collectionName);
  transaction::Methods trx(_ctx, {}, writeCollections, {}, trxOptions);

  if (auto res = co_await trx.beginAsync(); !res.ok()) {
    OperationOptions options;
    co_return OperationResult(res, options);
  }

  co_return co_await createDocument(&trx, collectionName, document, waitForSync,
                                    returnNew);
}

futures::Future<OperationResult> GraphCrud::removeVertex(
    std::string const& collectionName, std::string const& key,
    std::optional<RevisionId> rev, bool waitForSync, bool returnOld) {
  // check if the vertex collection is part of the graph
  Result checkVertexRes = internal::checkVertexCollectionAvailability(
      _vocbase, _graph, collectionName);
  if (checkVertexRes.fail()) {
    OperationOptions options;
    co_return OperationResult(checkVertexRes, options);
  }
  co_return co_await removeEdgeOrVertex(collectionName, key, rev, waitForSync,
                                        returnOld);
}

futures::Future<OperationResult> GraphCrud::getDocument(
    std::string const& collectionName, std::string const& key,
    std::optional<RevisionId> rev) {
  OperationOptions options;
  options.ignoreRevs = !rev.has_value();

  auto searchBuffer = _getSearchSlice(key, rev);
  VPackSlice search{searchBuffer->data()};

  // find and load collection given by name or identifier
  SingleCollectionTransaction trx(_ctx, collectionName, AccessMode::Type::READ);
  trx.addHint(transaction::Hints::Hint::SINGLE_OPERATION);

  Result res = co_await trx.beginAsync();

  if (!res.ok()) {
    co_return OperationResult(res, options);
  }

  OperationResult result =
      co_await trx.documentAsync(collectionName, search, options);

  res = co_await trx.finishAsync(result.result);

  if (result.ok() && res.fail()) {
    co_return OperationResult(res, options);
  }
  co_return result;
}

futures::Future<OperationResult> GraphCrud::modifyDocument(
    std::string const& collectionName, std::string const& key,
    VPackSlice document, bool isPatch, std::optional<RevisionId> rev,
    bool waitForSync, bool returnOld, bool returnNew, bool keepNull,
    transaction::Methods& trx) {
  // extract the revision, if single document variant and header given:
  std::unique_ptr<VPackBuilder> builder;

  VPackSlice keyInBody = document.get(StaticStrings::KeyString);
  if ((rev && RevisionId::fromSlice(document) != rev.value()) ||
      keyInBody.isNone() || keyInBody.isNull() ||
      (keyInBody.isString() && keyInBody.copyString() != key)) {
    // We need to rewrite the document with the given revision and key:
    builder = std::make_unique<VPackBuilder>();
    {
      VPackObjectBuilder guard(builder.get());
      TRI_SanitizeObject(document, *builder);
      builder->add(StaticStrings::KeyString, VPackValue(key));
      if (rev) {
        builder->add(StaticStrings::RevString,
                     VPackValue(rev.value().toString()));
      }
    }
    document = builder->slice();
  }

  OperationOptions options;
  options.ignoreRevs = !rev.has_value();
  options.waitForSync = waitForSync;
  options.returnNew = returnNew;
  options.returnOld = returnOld;
  OperationResult result(Result(), options);

  if (isPatch) {
    options.keepNull = keepNull;
    result = co_await trx.updateAsync(collectionName, document, options);
  } else {
    result = co_await trx.replaceAsync(collectionName, document, options);
  }

  Result res = co_await trx.finishAsync(result.result);

  if (result.ok() && res.fail()) {
    co_return OperationResult(res, options);
  }
  co_return result;
}

futures::Future<OperationResult> GraphCrud::createDocument(
    transaction::Methods* trx, std::string const& collectionName,
    VPackSlice document, bool waitForSync, bool returnNew) {
  OperationOptions options;
  options.waitForSync = waitForSync;
  options.returnNew = returnNew;

  OperationResult result =
      co_await trx->insertAsync(collectionName, document, options);
  result.result = co_await trx->finishAsync(result.result);

  co_return result;
}

futures::Future<
    std::pair<OperationResult, std::unique_ptr<transaction::Methods>>>
GraphCrud::validateEdge(std::string const& definitionName,
                        const VPackSlice& document, bool waitForSync,
                        bool isUpdate) {
  std::string fromCollectionName;
  std::string fromCollectionKey;
  std::string toCollectionName;
  std::string toCollectionKey;

  auto [res, foundEdgeDefinition] =
      validateEdgeContent(document, fromCollectionName, fromCollectionKey,
                          toCollectionName, toCollectionKey, isUpdate);
  if (res.fail()) {
    co_return std::make_pair(std::move(res), nullptr);
  }

  std::vector<std::string> readCollections;
  std::vector<std::string> writeCollections;
  std::vector<std::string> exclusiveCollections;

  if (foundEdgeDefinition) {
    readCollections.emplace_back(fromCollectionName);
    readCollections.emplace_back(toCollectionName);
  }
  writeCollections.emplace_back(definitionName);

  transaction::Options trxOptions;
  trxOptions.waitForSync = waitForSync;

  auto trx = std::make_unique<transaction::Methods>(
      _ctx, readCollections, writeCollections, exclusiveCollections,
      trxOptions);

  Result tRes = co_await trx->beginAsync();

  if (!tRes.ok()) {
    OperationOptions options;
    co_return std::make_pair(OperationResult(tRes, options), nullptr);
  }

  if (foundEdgeDefinition) {
    res = co_await validateEdgeVertices(fromCollectionName, fromCollectionKey,
                                        toCollectionName, toCollectionKey,
                                        *trx.get());

    if (res.fail()) {
      co_return std::make_pair(std::move(res), nullptr);
    }
  }

  co_return std::make_pair(std::move(res), std::move(trx));
}

async<OperationResult> GraphCrud::validateEdgeVertices(
    std::string const& fromCollectionName, std::string const& fromCollectionKey,
    std::string const& toCollectionName, std::string const& toCollectionKey,
    transaction::Methods& trx) {
  VPackBuilder bT;
  {
    VPackObjectBuilder guard(&bT);
    bT.add(StaticStrings::KeyString, VPackValue(toCollectionKey));
  }

  VPackBuilder bF;
  {
    VPackObjectBuilder guard(&bF);
    bF.add(StaticStrings::KeyString, VPackValue(fromCollectionKey));
  }

  OperationOptions options;
  auto resultFrom =
      co_await trx.documentAsync(fromCollectionName, bF.slice(), options);
  auto resultTo =
      co_await trx.documentAsync(toCollectionName, bT.slice(), options);

  // actual result doesn't matter here
  if (resultFrom.ok() && resultTo.ok()) {
    co_return OperationResult(TRI_ERROR_NO_ERROR, options);
  } else {
    co_return OperationResult(TRI_ERROR_ARANGO_DOCUMENT_NOT_FOUND, options);
  }
}

std::pair<OperationResult, bool> GraphCrud::validateEdgeContent(
    const VPackSlice& document, std::string& fromCollectionName,
    std::string& fromCollectionKey, std::string& toCollectionName,
    std::string& toCollectionKey, bool isUpdate) {
  VPackSlice fromStringSlice = document.get(StaticStrings::FromString);
  VPackSlice toStringSlice = document.get(StaticStrings::ToString);
  OperationOptions options;

  // Validate from & to slices or
  // validate from || to slices
  auto validateSlices =
      [&](std::optional<VPackSlice> fromSlice,
          std::optional<VPackSlice> toSlice) -> OperationResult {
    if (fromSlice.has_value()) {
      std::string fromString = fromSlice.value().copyString();

      // _from part
      size_t pos = fromString.find('/');
      if (pos != std::string::npos) {
        fromCollectionName = fromString.substr(0, pos);
        // check if vertex collections are part of the graph definition
        auto foundFromRes = internal::checkVertexCollectionAvailability(
            _vocbase, _graph, fromCollectionName,
            internal::VertexValidationOrigin::FROM_ATTRIBUTE);
        if (foundFromRes.fail()) {
          return OperationResult(foundFromRes, options);
        }

        fromCollectionKey = fromString.substr(pos + 1, fromString.length());
      } else {
        return OperationResult(TRI_ERROR_ARANGO_INVALID_EDGE_ATTRIBUTE,
                               options);
      }
    }

    if (toSlice.has_value()) {
      std::string toString = toSlice.value().copyString();
      // _to part
      size_t pos = toString.find('/');
      if (pos != std::string::npos) {
        toCollectionName = toString.substr(0, pos);
        auto foundToRes = internal::checkVertexCollectionAvailability(
            _vocbase, _graph, toCollectionName,
            internal::VertexValidationOrigin::TO_ATTRIBUTE);
        if (foundToRes.fail()) {
          return OperationResult(foundToRes, options);
        }
        toCollectionKey = toString.substr(pos + 1, toString.length());
      } else {
        return OperationResult(TRI_ERROR_ARANGO_INVALID_EDGE_ATTRIBUTE,
                               options);
      }
    }

    return OperationResult(TRI_ERROR_NO_ERROR, options);
  };

  if (!fromStringSlice.isString() || !toStringSlice.isString()) {
    if (isUpdate) {
      // if the document is already available, we still need to do a
      // partial validation. This is because the document might have
      // only _from or only _to attributes defined. Which is totally fine
      // and valid.

      if (fromStringSlice.isString()) {
        // validate _from attribute
        auto sliceRes = validateSlices(fromStringSlice, std::nullopt);
        if (sliceRes.fail()) {
          return std::make_pair(std::move(sliceRes), false);
        }
      }
      if (toStringSlice.isString()) {
        // validate _to attribute
        auto sliceRes = validateSlices(std::nullopt, toStringSlice);
        if (sliceRes.fail()) {
          return std::make_pair(std::move(sliceRes), false);
        }
      }
      return std::make_pair(OperationResult(TRI_ERROR_NO_ERROR, options),
                            false);
    }
    return std::make_pair(
        OperationResult(TRI_ERROR_ARANGO_INVALID_EDGE_ATTRIBUTE, options),
        false);
  }

  auto sliceRes = validateSlices(fromStringSlice, toStringSlice);
  if (sliceRes.fail()) {
    return std::make_pair(std::move(sliceRes), true);
  }

  return std::make_pair(OperationResult(TRI_ERROR_NO_ERROR, options), true);
}

futures::Future<OperationResult> GraphCrud::removeEdgeOrVertex(
    std::string const& collectionName, std::string const& key,
    std::optional<RevisionId> rev, bool waitForSync, bool returnOld) {
  OperationOptions options;
  options.waitForSync = waitForSync;
  options.returnOld = returnOld;
  options.ignoreRevs = !rev.has_value();

  auto searchBuffer = _getSearchSlice(key, rev);
  VPackSlice search{searchBuffer->data()};

  // TODO We need to check all edge definitions and read in resulting edge
  //      collections to find incident edges.
  //      We must not allow to delete a vertex and leave hanging edges.
  //      But the user might not be allowed to read all graphs (in particular
  //      the edge definitions), nor have see/read/write permissions on all
  //      edge collections of interest.
  //      We'll have to look up the edges either way: But we have to refuse if
  //      the user isn't allowed to remove the documents. And we must not reveal
  //      the documents or edge collections, unless the user has permission to
  //      see them.

  // check for used edge definitions in ALL graphs
  GraphManager gmngr{_vocbase, _operationOrigin};

  std::unordered_set<std::string> possibleEdgeCollections;

  auto callback = [&](std::unique_ptr<Graph> graph) -> Result {
    checkForUsedEdgeCollections(*graph, collectionName,
                                possibleEdgeCollections);
    return Result{};
  };
  Result res = gmngr.applyOnAllGraphs(callback);
  if (res.fail()) {
    co_return OperationResult(res, options);
  }

  auto edgeCollections = _graph.edgeCollections();
  std::vector<std::string> trxCollections;

  trxCollections.emplace_back(collectionName);

  CollectionNameResolver resolver{_vocbase};
  for (auto const& it : edgeCollections) {
    trxCollections.emplace_back(it);
    auto col = resolver.getCollection(it);
    if (col && col->isSmart() && col->type() == TRI_COL_TYPE_EDGE) {
      for (auto const& rn : col->realNames()) {
        trxCollections.emplace_back(rn);
      }
    }
  }
  for (auto const& it : possibleEdgeCollections) {
    trxCollections.emplace_back(it);  // add to trx collections
    edgeCollections.emplace(
        it);  // but also to edgeCollections for later iteration
  }

  transaction::Options trxOptions;
  trxOptions.waitForSync = waitForSync;
  transaction::Methods trx{_ctx, {}, trxCollections, {}, trxOptions};
  trx.addHint(transaction::Hints::Hint::GLOBAL_MANAGED);

  res = co_await trx.beginAsync();

  if (!res.ok()) {
    co_return OperationResult(res, options);
  }

  OperationResult result =
      co_await trx.removeAsync(collectionName, search, options);

  {
    aql::QueryString const queryString{
        std::string_view("/*removeEdgeOrVertex*/ FOR e IN @@collection "
                         "FILTER e._from == @toDeleteId "
                         "OR e._to == @toDeleteId "
                         "REMOVE e IN @@collection")};

    std::string const toDeleteId = collectionName + "/" + key;

    for (auto const& edgeCollection : edgeCollections) {
      auto bindVars = std::make_shared<VPackBuilder>();
      bindVars->add(VPackValue(VPackValueType::Object));
      bindVars->add("@collection", VPackValue(edgeCollection));
      bindVars->add("toDeleteId", VPackValue(toDeleteId));
      bindVars->close();

      auto query = aql::Query::create(_ctx, queryString, std::move(bindVars));
      auto queryResult = query->executeSync();

      if (queryResult.result.fail()) {
        co_return OperationResult(std::move(queryResult.result), options);
      }
    }
  }

  res = co_await trx.finishAsync(result.result);

  if (result.ok() && res.fail()) {
    co_return OperationResult(res, options);
  }
  co_return result;
}

void GraphCrud::checkForUsedEdgeCollections(
    const Graph& graph, std::string const& collectionName,
    std::unordered_set<std::string>& possibleEdgeCollections) {
  for (auto const& it : graph.edgeDefinitions()) {
    if (it.second.isVertexCollectionUsed(collectionName)) {
      possibleEdgeCollections.emplace(it.second.getName());
    }
  }
}
