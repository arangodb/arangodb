/* jshint esnext: true */

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2014-2024 ArangoDB GmbH, Cologne, Germany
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

const gm = require('@arangodb/general-graph');
const vn = 'UnitTestVertexCollection';
const en = 'UnitTestEdgeCollection';
const gh = require('@arangodb/graph/helpers');

function namedGraphSuite() {
  /* *********************************************************************
   * Graph under test:
   *
   *  A -> B  ->  C -> D
   *      /|\    \|/
   *       E  <-  F
   *
   ***********************************************************************/
  const gn = 'UnitTestGraph';

  return {

    setUpAll: function () {
      gh.cleanup();
      gh.createBaseGraph();
      try {
        gm._drop(gn);
      } catch (e) {
        // It is expected that this graph does not exist.
      }
      gm._create(gn, [gm._relation(en, vn, vn)]);
    },

    tearDownAll: function () {
      gm._drop(gn);
      gh.cleanup();
    },

    testGraphNameAccessFromParser: function () {
      let queries = [
        [ 'FOR x IN OUTBOUND @startId GRAPH @graph RETURN x', { graph: gn, startId: gh.vertex.B } ],
        [ 'FOR x IN OUTBOUND @startId GRAPH ' + gn + ' RETURN x', { startId: gh.vertex.B } ],
        [ 'FOR x IN OUTBOUND @startId GRAPH "' + gn + '" RETURN x', { startId: gh.vertex.B } ],
        [ 'FOR x IN OUTBOUND @startId GRAPH `' + gn + '` RETURN x', { startId: gh.vertex.B } ],
        [ 'FOR x IN OUTBOUND @startId GRAPH \'' + gn + '\' RETURN x', { startId: gh.vertex.B } ],
      ];

      queries.forEach(function(query) {
        let nodes = db._createStatement({query: query[0], bindVars: query[1]}).explain().plan.nodes;
        assertEqual("TraversalNode", nodes[1].type); 
        assertEqual("UnitTestGraph", nodes[1].graph);
      });
    },

    testNamedUniqueEdgesOnPath: function () {
      var query = 'FOR x IN 6 OUTBOUND @startId GRAPH @graph RETURN x._id';
      var bindVars = {
        graph: gn,
        startId: gh.vertex.A
      };
      // No result A->B->C->F->E->B (->C) is already used!
      var result = db._query(query, bindVars).toArray();
      assertEqual(result.length, 0);

      query = 'FOR x, e, p IN 2 ANY @startId GRAPH @graph SORT x._id ASC ' +
        'RETURN {v: x._id, edges: p.edges, vertices: p.vertices}';
      result = db._query(query, bindVars).toArray();

      // result: A->B->C
      // result: A->B<-E
      // Invalid result: A->B<-A
      assertEqual(result.length, 2);
      assertEqual(result[0].v, gh.vertex.C);
      assertEqual(result[0].edges.length, 2);
      assertEqual(result[0].edges[0]._id, gh.edge.AB);
      assertEqual(result[0].edges[1]._id, gh.edge.BC);

      assertEqual(result[0].vertices.length, 3);
      assertEqual(result[0].vertices[0]._id, gh.vertex.A);
      assertEqual(result[0].vertices[1]._id, gh.vertex.B);
      assertEqual(result[0].vertices[2]._id, gh.vertex.C);
      assertEqual(result[1].v, gh.vertex.E);
      assertEqual(result[1].edges.length, 2);
      assertEqual(result[1].edges[0]._id, gh.edge.AB);
      assertEqual(result[1].edges[1]._id, gh.edge.EB);

      assertEqual(result[1].vertices.length, 3);
      assertEqual(result[1].vertices[0]._id, gh.vertex.A);
      assertEqual(result[1].vertices[1]._id, gh.vertex.B);
      assertEqual(result[1].vertices[2]._id, gh.vertex.E);

      query = `FOR x IN 1 ANY @startId GRAPH @graph
      FOR y IN 1 ANY x GRAPH @graph
      SORT y._id ASC RETURN y._id`;
      result = db._query(query, bindVars).toArray();

      // result: A->B<-A
      // result: A->B->C
      // result: A->B<-E
      // The second traversal resets the path
      assertEqual(result.length, 3);
      assertEqual(result[0], gh.vertex.A);
      assertEqual(result[1], gh.vertex.C);
      assertEqual(result[2], gh.vertex.E);
    }
  };
}

jsunity.run(namedGraphSuite);
return jsunity.done();
