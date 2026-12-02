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
const {assertEqual, assertTrue} = jsunity.jsUnity.assertions;

var _ = require('lodash');
const db = require('internal').db;
const gh = require("@arangodb/graph/helpers");
const {
  executeQuery,
  executeJson } = require("@arangodb/aql-helper");

function complexInternaSuite() {
  var ruleName = 'optimize-traversals';
  var paramEnabled = {optimizer: {rules: ['-all', '+' + ruleName]}};
  var opts = _.clone(paramEnabled);

  return {

    setUp: function () {
      opts.allPlans = true;
      opts.verbosePlans = true;
      gh.cleanup();
      gh.createBaseGraph();
    },

    tearDown: gh.cleanup,

    testMultipleBlocksResult: function () {
      var query = `WITH ${gh.vn}
      FOR x IN OUTBOUND @startId @@eCol
      SORT x._key RETURN x`;
      var amount = 10000;
      var startId = gh.vn + '/test';
      var bindVars = {
        '@eCol': gh.en,
        'startId': startId
      };
      gh.vc.save({_key: startId.split('/')[1]});

      // Insert amount many edges and vertices into the collections.
      for (var i = 0; i < amount; ++i) {
        var tmp = gh.vc.save({_key: '' + i})._id;
        gh.ec.save(startId, tmp, {});
      }

      // Check that we can get all of them out again.
      var result = executeQuery(query, bindVars).toArray();
      // Internally: The Query selects elements in chunks, check that nothing is lost.
      assertEqual(result.length, amount);
      var plans = db._createStatement({query: query, bindVars: bindVars, options: opts}).explain().plans;
      plans.forEach(function (plan) {
        var jsonResult = executeJson(plan, {optimizer: {rules: ['-all']}}).json;
        assertEqual(jsonResult, result, query);
      });
    },

    testSkipSome: function () {
      const query = `WITH ${gh.vn}
      FOR x, e, p IN 1..2 OUTBOUND @startId @@eCol
      LIMIT 4, 100
      RETURN p.vertices[1]._key`;
      const startId = gh.vn + '/start';
      const bindVars = {
        '@eCol': gh.en,
        'startId': startId
      };
      gh.vc.save({_key: startId.split('/')[1]});

      // Insert amount many edges and vertices into the collections.
      for (let i = 0; i < 3; ++i) {
        const tmp = gh.vc.save({_key: '' + i})._id;
        gh.ec.save(startId, tmp, {});
        for (let k = 0; k < 3; ++k) {
          const tmp2 = gh.vc.save({_key: '' + i + '_' + k})._id;
          gh.ec.save(tmp, tmp2, {});
        }
      }

      /*
                   /-> 0_0
               -> 0 -> 0_1
             /     \-> 0_2
            |
            |      /-> 1_0
         start -> 1 -> 1_1
            |      \-> 1_2
            |
             \     /-> 2_0
               -> 2 -> 2_1
                   \-> 2_2
       */

      const isValidResult = result => {
        return true
          // all results must be depth 1 vertices
          && result.every(v => -1 !== ['0', '1', '2'].indexOf(v))
          // we expect exactly 8 results
          && result.length === 8
          // but only two different vertices (because we skipped one subtree)
          && _.uniq(result).length === 2
          // first one (any) of the subtrees must be returned, then the other
          && _.uniq(result.slice(0, 4)).length === 1
          && _.uniq(result.slice(4, 8)).length === 1;
      };

      // Check that we can get all of them out again.
      const result = executeQuery(query, bindVars).toArray();
      assertTrue(isValidResult(result), result);

      // Each of the 3 parts of this graph contains of 4 nodes, one connected to the start.
      // And 3 connected to the first one. As we do a depth first traversal we expect to skip
      // exactly one sub-tree. Therefor we expect exactly two sub-trees to be traversed.

      const plans = db._createStatement({query: query, bindVars: bindVars, options: opts}).explain().plans;
      plans.forEach(function (plan) {
        var jsonResult = executeJson(plan, {optimizer: {rules: ['-all']}}).json;
        assertTrue(isValidResult(jsonResult), JSON.stringify({jsonResult, plan}));
      });
    },

  };
}

jsunity.run(complexInternaSuite);
return jsunity.done();
