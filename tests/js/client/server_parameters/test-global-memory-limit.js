/*jshint globalstrict:false, strict:false */
/* global getOptions, assertEqual, assertTrue, assertMatch, fail, arango */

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

if (getOptions === true) {
  return {
    'query.global-memory-limit': "6000000",
    'query.memory-limit': "5000000"
  };
}
const jsunity = require('jsunity');
const errors = require('@arangodb').errors;
const cn = "UnitTestsCollection";
const db = require('internal').db;
let IM = global.instanceManager;

function testSuite() {
  return {
    testQueryBelowGlobalLimit: function() {
      let result = db._query("FOR i IN 1..1000 RETURN i").toArray();
      assertEqual(1000, result.length);
    },
    
    testQueryAboveGlobalLimit: function() {
      // start a background query that will allocate some memory and then goes to sleep
      const job = arango.POST_RAW("/_api/cursor",
        { query: "LET testi = (FOR i IN 1..100000 RETURN CONCAT('testmann-der-fuxx', i)) LET s = SLEEP(9000) RETURN { s, testi }" },
        { "x-arango-async": "store" });
      assertEqual(202, job.code, job);
      const jobId = job.headers["x-arango-async-id"];
      // wait until this query has started
      let queries = require("@arangodb/aql/queries");
      let current = [];
      let tries = 0;
      while (tries++ < 60) {
        current = queries.current().filter((q) => q.query.match(/testmann-der-fuxx/));
        if (current.length > 0) {
          break;
        }
        require("internal").sleep(0.5);
      }
      assertEqual(1, current.length);
      // other query has started
      // now give it a second to make sure it has allocated _some_ memory
      require("internal").sleep(1.0);

      const previousValue = IM.getMetric("arangodb_aql_global_query_memory_limit_reached_total");
      try {
        // we expect this query here to violate the global memory limit, because some memory is already
        // allocated by the other, sleeping query
        db._query("LET testi = (FOR i IN 1..10000 FOR j IN 1..100 RETURN CONCAT('testmann-der-fuxxx', i, j)) RETURN testi");
        fail();
      } catch (err) {
        assertEqual(errors.ERROR_RESOURCE_LIMIT.code, err.errorNum);
        assertMatch(/global/, err.errorMessage);
      } finally {
        // kill the other long-running query
        queries.kill(current[0].id);
        // drop the stored job result so it does not leak into later tests
        let jobTries = 0;
        while (arango.PUT_RAW(`/_api/job/${jobId}`, {}).code === 204) {
          assertTrue(++jobTries < 300, "background query did not finish after kill");
          require("internal").sleep(0.1);
        }
      }
      
      const currentValue = IM.getMetric("arangodb_aql_global_query_memory_limit_reached_total");
      assertTrue(currentValue > previousValue);
    },
    
  };
}

jsunity.run(testSuite);
return jsunity.done();
