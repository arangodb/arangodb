/* jshint esnext: true */

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
// / Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
// /
// / Licensed under the Business Source License 1.1 (the "License");
// / you may not use this file except in compliance with the License.
// / You may obtain a copy of the License at
// /
// /     https://github.com/arangodb/arangodb/blob/devel/LICENSE
// /
// / Unless required by applicable law or agreed to in writing, software
// / distributed under the License is distributed on an "AS IS" BASIS,
// / WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// / See the License for the specific language governing permissions and
// / limitations under the License.
// /
// / Copyright holder is ArangoDB GmbH, Cologne, Germany
// /
// //////////////////////////////////////////////////////////////////////////////

'use strict';

const jsunity = require('jsunity');
const {assertEqual, assertTrue, assertFalse, fail} = jsunity.jsUnity.assertions;

const internal = require('internal');
const db = require('internal').db;

function traversalBatchingSuite() {
  const vertices = "UnitTestTraversalBatchVertices";
  const edgeCollections = ["UnitTestTraversalBatchEdges1", "UnitTestTraversalBatchEdges2"];
  const edgeCount = 2500;
  const expected = edgeCollections.flatMap(name =>
    Array.from({length: edgeCount}, (_, i) => `${name}/e${i}`)).sort();

  function checkTraversal(indexName, fields) {
    const indexHint = {};
    for (const name of edgeCollections) {
      indexHint[name] = {outbound: {base: indexName}};
    }

    // Start a graph traversal from the `start` vertex.
    // Follow outgoing edges exactly one step, using both edge collections.
    const query = `
      WITH ${vertices}
      FOR v, e IN 1..1 OUTBOUND @start ${edgeCollections.join(", ")}
        OPTIONS {order: "bfs", indexHint: ${JSON.stringify(indexHint)}}
        RETURN e._id`;
    const bindVars = {start: `${vertices}/start`};

    // Disable the cluster-one-shard rule so that the Coordinator requests batches from the DBServer.
    const options = {optimizer: {rules: ["-cluster-one-shard"]}};

    // Check that the traversal returns all edges.
    const actual = db._query(query, bindVars, options).toArray().sort();
    assertEqual(expected.length, actual.length);
    assertEqual(expected, actual);
  }

  return {
    setUpAll: function () {
      db._create(vertices, {numberOfShards: 1, replicationFactor: 1});
      db._collection(vertices).insert([{_key: "start"}, {_key: "target"}]);
      for (const name of edgeCollections) {
        // Make the edge collections follow the vertex collection's shard placement.
        // Since we gave the vertex collection one shard, their data is placed together on the same DBServer.
        const edges = db._createEdgeCollection(name, {distributeShardsLike: vertices});
        // `nonCovering` finds outgoing edges, but must read edge documents to obtain `_to`.
        edges.ensureIndex({type: "persistent", name: "nonCovering", fields: ["_from"]});
        // `covering` can obtain both endpoints directly from the index.
        edges.ensureIndex({type: "persistent", name: "covering", fields: ["_from", "_to"]});
        edges.insert(Array.from({length: edgeCount}, (_, i) => ({
          _key: `e${i}`, _from: `${vertices}/start`, _to: `${vertices}/target`
        })));
      }
    },

    tearDownAll: function () {
      for (const name of edgeCollections) {
        db._drop(name);
      }
      db._drop(vertices);
    },

    testNonCoveringCacheRefill: function () {
      checkTraversal("nonCovering", ["_from"]);
    },

    testCoveringIndexControl: function () {
      checkTraversal("covering", ["_from", "_to"]);
    }
  };
}

if (internal.isCluster()) {
  jsunity.run(traversalBatchingSuite);
}
return jsunity.done();
