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
const errors = require('@arangodb').errors;
const gm = require('@arangodb/general-graph');
const gh = require('@arangodb/graph/helpers');

const vn = 'UnitTestVertexCollection';
const en = 'UnitTestEdgeCollection';

function multiCollectionGraphSuite() {
  /* *********************************************************************
   * Graph under test:
   *
   *  A -> B -> C -> D <-E2- V2:G
   *      /|\  \|/
   *       E <- F
   *
   ***********************************************************************/
  const gn = 'UnitTestGraph';
  const vn2 = 'UnitTestVertexCollection2';
  const en2 = 'UnitTestEdgeCollection2';

  return {

    setUpAll: function () {
      gh.cleanup();
      try {
        gm._drop(gn);
      } catch (e) {
        // It is expected that this graph does not exist.
      }
      db._drop(vn2);
      db._drop(en2);
      gh.createBaseGraph();
      gm._create(gn, [gm._relation(en, vn, vn), gm._relation(en2, vn2, vn)]);
      db[vn2].save({_key: 'G'});
      db[en2].save(vn2 + '/G', vn + '/D', {});
    },

    tearDownAll: function () {
      gm._drop(gn);
      db._drop(vn2);
      db._drop(en2);
      gh.cleanup();
    },

    testEdgeCollectionBindParameterNonExisting: function () {
      var query = `WITH ${vn}
      FOR x, e, p IN OUTBOUND '${gh.vertex.B}' @@eCol
      SORT x._key
      RETURN {vertex: x, path: p}`;
      var bindVars = {
        '@eCol': 'FleischmannNonExisting'
      };
      try {
        db._query(query, bindVars);
        fail();
      } catch (e) {
        assertEqual(e.errorNum, errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND.code);
      }
    },
    
    testEdgeCollectionBindParameterNoColNonExisting: function () {
      var query = `WITH ${vn}
      FOR x, e, p IN OUTBOUND '${gh.vertex.B}' @eCol
      SORT x._key
      RETURN {vertex: x, path: p}`;
      var bindVars = {
        'eCol': 'FleischmannNonExisting'
      };
      try {
        db._query(query, bindVars);
        fail();
      } catch (e) {
        assertEqual(e.errorNum, errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND.code);
      }
    },

    testOtherCollectionAttributeAccessInput: function () {
      var query = `WITH ${vn}
      FOR y IN @@vCol
      FOR x IN OUTBOUND y._id @@eCol
      SORT x._id ASC
      RETURN x._id`;
      var bindVars = {
        '@eCol': en,
        '@vCol': vn
      };
      var result = db._query(query, bindVars).toArray();
      assertEqual(result.length, 6);
      assertEqual(result[0], gh.vertex.B);
      assertEqual(result[1], gh.vertex.B);
      assertEqual(result[2], gh.vertex.C);
      assertEqual(result[3], gh.vertex.D);
      assertEqual(result[4], gh.vertex.E);
      assertEqual(result[5], gh.vertex.F);
    },

    testTraversalAttributeAccessInput: function () {
      var query = `WITH ${vn}
      FOR x IN OUTBOUND @startId @@eCol
      FOR y IN OUTBOUND x._id @@eCol
      SORT y._id ASC
      RETURN y._id`;
      var bindVars = {
        '@eCol': en,
        'startId': gh.vertex.A
      };
      var result = db._query(query, bindVars).toArray();
      assertEqual(result.length, 1);
      assertEqual(result[0], gh.vertex.C);
    },

    testTraversalLetIdInput: function () {
      var query = `WITH ${vn}
      FOR x IN OUTBOUND @startId @@eCol
      LET next = x._id
      FOR y IN OUTBOUND next @@eCol
      SORT y._id ASC
      RETURN y._id`;
      var bindVars = {
        '@eCol': en,
        'startId': gh.vertex.A
      };
      var result = db._query(query, bindVars).toArray();
      assertEqual(result.length, 1);
      assertEqual(result[0], gh.vertex.C);
    },

    testTraversalLetDocInput: function () {
      var query = `WITH ${vn}
      FOR x IN OUTBOUND @startId @@eCol
      LET next = x
      FOR y IN OUTBOUND next @@eCol
      SORT y._id ASC
      RETURN y._id`;
      var bindVars = {
        '@eCol': en,
        'startId': gh.vertex.A
      };
      var result = db._query(query, bindVars).toArray();
      assertEqual(result.length, 1);
      assertEqual(result[0], gh.vertex.C);
    }

  };
}

jsunity.run(multiCollectionGraphSuite);
return jsunity.done();
