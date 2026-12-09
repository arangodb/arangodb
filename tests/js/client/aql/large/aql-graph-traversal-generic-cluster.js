/*jshint globalstrict:true, strict:true, esnext: true */
/*global assertTrue, instanceManager */

"use strict";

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

const {makeGraphTraversalSuite, metaTests} = require('@arangodb/testutils/aql-graph-traversal-generic-tests.js');

const jsunity = require('jsunity');
const internal = require("internal");
let IM = global.instanceManager;

function graphTraversalGenericGeneralGraphClusterSuite() {
  return makeGraphTraversalSuite(protoGraph => protoGraph.prepareGeneralGraphs());
}

function graphTraversalGenericMetaSuite() {
  return Object.assign({}, metaTests);
}

let beforeQueries;
let beforeTrxs;

function checkMetricsSuite() {
  return {
    testCheckMetrics : function() {
      internal.wait(0.5);  // Wait until metrics updated
      let afterQueries = IM.getMetric("arangodb_dirty_read_queries_total");
      let afterTrxs = IM.getMetric("arangodb_dirty_read_transactions_total");
      // The following checks that indeed dirty reads have been happening. The
      // tests execute well over a thousand queries, so we should be on the safe
      // side with the threshold 10, even if some tests might be removed in
      // the future.
      assertTrue(afterQueries - beforeQueries < 10);
      assertTrue(afterTrxs - beforeTrxs < 10);
    }
  };
}

// We want to verify that this testsuite runs without dirty reads, therefore
// we check some metrics before and after:
beforeQueries = IM.getMetric("arangodb_dirty_read_queries_total");
beforeTrxs = IM.getMetric("arangodb_dirty_read_transactions_total");

jsunity.run(graphTraversalGenericGeneralGraphClusterSuite);
jsunity.run(graphTraversalGenericMetaSuite);

jsunity.run(checkMetricsSuite);

return jsunity.done();
