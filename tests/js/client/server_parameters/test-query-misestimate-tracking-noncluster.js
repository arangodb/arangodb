/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global getOptions */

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
// //////////////////////////////////////////////////////////////////////////////

'use strict';
const jsunity = require('jsunity');
const {assertEqual} = jsunity.jsUnity.assertions;
const arangodb = require('@arangodb');
const arango = arangodb.arango;
const db = arangodb.db;

const cn = "UnitTestsMisestimateTracking";

if (getOptions === true) {
  return {
    'query.misestimate-factor': '10',
    'query.tracking-with-querystring': 'false',
    'query.tracking-with-datasources': 'false',
  };
}

function QueryMisestimateTrackingSuite() {
  return {
    setUpAll: function () {
      db._create(cn);
      db[cn].ensureIndex({ type: "persistent", fields: ["value"], name: "byValue" });
      let docs = [];
      for (let i = 0; i < 1000; ++i) {
        docs.push({ value: i });
      }
      db[cn].insert(docs);
    },

    tearDownAll: function () {
      db._drop(cn);
    },

    testStoredPlanHidesCollectionsAndIndexes: function () {
      arango.PUT("/_api/query/properties", { slowQueryThreshold: 0 });
      arango.DELETE("/_api/query/slow");
      db._query(`FOR doc IN ${cn} FILTER doc.value == 1 RETURN doc._key`).toArray();
      let entry = arango.GET("/_api/query/slow").filter((e) => e.plan !== undefined).pop();
      let index = entry.plan.nodes.filter((n) => n.t === "Index")[0];
      assertEqual(undefined, index.c);
      assertEqual(1, index.ix.length);
      assertEqual("persistent", index.ix[0].t);
      assertEqual(undefined, index.ix[0].n);
      assertEqual(undefined, index.ix[0].f);
      assertEqual(-1, JSON.stringify(entry).indexOf("byValue"));
      assertEqual(-1, JSON.stringify(entry).indexOf(cn));
    },
  };
}

jsunity.run(QueryMisestimateTrackingSuite);
return jsunity.done();
