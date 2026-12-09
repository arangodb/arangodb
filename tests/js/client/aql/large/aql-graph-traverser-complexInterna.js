/* jshint esnext: true */
/* global arango*/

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
const errors = require('@arangodb').errors;
let IM = global.instanceManager;
const gh = require("@arangodb/graph/helpers");
const {executeQuery} = require("@arangodb/aql-helper");

function complexInternaSuite() {
  return {

    setUp: function () {
      gh.cleanup();
      gh.createBaseGraph();
    },

    tearDown: gh.cleanup,

    testUnknownVertexCollection: function () {
      const vn2 = 'UnitTestVertexCollectionOther';
      db._drop(vn2);
      const vc2 = db._create(vn2);
      gh.vc.save({_key: '1'});
      vc2.save({_key: '1'});
      gh.ec.save(gh.vn + '/1', vn2 + '/1', {});

      // [GraphRefactor] Note: Eventually related to #GORDO-1361
      // Currently we always load the start vertex, even if it might not be required.
      // Therefore, "WITH ${gh.vn}" have been added here. This can be improved, after we
      // are capable of handling the issue: #GORDO-1360.
      var query = `WITH ${gh.vn}, ${vn2}
      FOR x IN OUTBOUND @startId @@eCol
      RETURN x`;
      var bindVars = {
        '@eCol': gh.en,
        'startId': gh.vn + '/1'
      };
      // NOTE: vn2 is not explicitly named in AQL
      var result = executeQuery(query, bindVars).toArray();
      assertEqual(result.length, 1);
      assertEqual(result[0]._id, vn2 + '/1');
      db._drop(vn2);
    },

    testStepsFromLet: function () {
      var query = `WITH ${gh.vn}
      LET s = 1
      FOR x IN s OUTBOUND @startId @@eCol
      RETURN x`;
      var bindVars = {
        '@eCol': gh.en,
        'startId': gh.vertex.A
      };

      var result = executeQuery(query, bindVars).toArray();
      assertEqual(result.length, 1);
      assertEqual(result[0]._id, gh.vertex.B);
    },

    testManyResults: function () {
      var query = `WITH ${gh.vn}
      FOR x IN OUTBOUND @startId @@eCol
      RETURN x._key`;
      var startId = gh.vn + '/many';
      var bindVars = {
        '@eCol': gh.en,
        'startId': startId
      };
      gh.vc.save({_key: startId.split('/')[1]});
      var amount = 10000;
      for (var i = 0; i < amount; ++i) {
        var _id = gh.vc.save({});
        gh.ec.save(startId, _id, {});
      }
      var result = executeQuery(query, bindVars);
      var found = 0;
      // Count has to be correct
      assertEqual(result.count(), amount);
      while (result.hasNext()) {
        result.next();
        ++found;
      }
      // All elements must be enumerated
      assertEqual(found, amount);
    },

    testTailRecursion: function () {
      // This test is to make sure their is no
      // inifinite callstack in getSome() API
      let count = (IM.options.isInstrumented)? 1000 : 100000;
      let query = `
      WITH ${gh.vn}
      FOR id IN 0..${count}
      FOR v IN OUTBOUND CONCAT("${gh.vn}/foobar", id) ${gh.en}
      RETURN v
      `;

      let res = executeQuery(query);
      assertEqual(res.count(), 0);
      // With inifinit callstack in getSome this
      // test will segfault
    },

    testEdgeOptimizeAboveMinDepth: function () {
      // The query should return depth 1
      // Because gh.edge.[1] == null => null != gh.edge.BC => ok
      // And not depth 2/3 because gh.edge.[1]._id == gh.edge.BC => not okay
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..3 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      RETURN v._id`;

      let res = executeQuery(query);
      assertEqual(res.count(), 1);
      assertEqual(res.toArray(), [gh.vertex.B]);
    },

    testVertexOptimizeAboveMinDepth: function () {
      // The query should return depth 1
      // Because vertices[2] == null => null != gh.vertex.C => ok
      // And not depth 2/3 because vertices[3]._id == gh.vertex.C => not okay
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..3 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;

      let res = executeQuery(query);
      assertEqual(res.count(), 1);
      assertEqual(res.toArray(), [gh.vertex.B]);
    },

    testPathOptimizeAboveMinDepth: function () {
      // The query should return depth 1
      // Because vertices[2] == null => null != gh.vertex.C => ok
      // And not depth 2/3 because vertices[3]._id == gh.vertex.C => not okay
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..3 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;

      let res = executeQuery(query);
      assertEqual(res.count(), 1);
      assertEqual(res.toArray(), [gh.vertex.B]);
    },

    testLargeMaxDepth: function () {
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..4294967295 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;

      let res = executeQuery(query);
      assertEqual(res.count(), 1);
      assertEqual(res.toArray(), [gh.vertex.B]);
    },

    testInt64MaxMaxDepth: function () {
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..9223372036854775807 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;

      let res = executeQuery(query);
      assertEqual(res.count(), 1);
      assertEqual(res.toArray(), [gh.vertex.B]);
    },


    testEvenLargerMaxDepth: function () {
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..18446744073709551615 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;

      try {
        executeQuery(query);
        fail();
      } catch (e) {
        assertEqual(e.errorNum, errors.ERROR_QUERY_PARSE.code);
      }
    },

    testNegativeMinDepth: function () {
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN -1..3 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;
      try {
        executeQuery(query);
        fail();
      } catch (e) {
        assertEqual(e.errorNum, errors.ERROR_QUERY_PARSE.code);
      }
    },

    testNegativeMaxDepth: function () {
      let query = `
      WITH ${gh.vn}
      FOR v, e, p IN 1..-3 OUTBOUND "${gh.vn}/A" ${gh.en}
      FILTER p.edges[1]._id != "${gh.edge.BC}"
      FILTER p.vertices[2]._id != "${gh.vertex.C}"
      RETURN v._id`;

      try {
        executeQuery(query);
        fail();
      } catch (e) {
        assertEqual(e.errorNum, errors.ERROR_QUERY_PARSE.code);
      }
    },

  };
}

jsunity.run(complexInternaSuite);
return jsunity.done();
