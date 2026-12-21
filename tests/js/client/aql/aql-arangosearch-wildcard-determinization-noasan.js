/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertEqual, assertTrue, fail */

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
// / Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
// /
// / Licensed under the Business Source License 1.1 (the "License");
// / you may not use this file except in compliance with the License.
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

const jsunity = require("jsunity");
const arangodb = require("@arangodb");
const db = arangodb.db;
const internal = require("internal");
const errors = internal.errors;

function wildcardDeterminizationBudgetSuite() {
  const dbName = "WildcardDeterminizationBudget";
  let pattern = "%_a" + "_".repeat(25);
  const query = `FOR d IN v SEARCH LIKE(d.name, "${pattern}") OPTIONS { waitForSync: true } RETURN d`;

  // Allowance for the time check, which runs between determinization steps,
  // and for work done before that loop starts.
  const slack = 2.0;

  function assertBudget(maxRuntime, determinizationShouldTimeout = true) {
    const options = maxRuntime > 0 ? {'maxRuntime': maxRuntime} : {};
    const started = internal.time();
    try {
      db._query(query, {}, options).toArray();
      fail("pathological wildcard should have been rejected, maxRuntime=" +
           maxRuntime);
    } catch (e) {
      const elapsed = internal.time() - started;

      const errQueryTimeoutMsg = "query killed";
      const errDetBudgetExceededMsg = "determinization budget";

      if (determinizationShouldTimeout) {
        //  Query should timeout first
        assertTrue(e.errorMessage.includes(errQueryTimeoutMsg));
        assertTrue(elapsed >= maxRuntime,
          `elapsed ${elapsed}s, expected query budget of ${maxRuntime}s to timeout before` +
          `pattern determinization budget`);
      } else {
        //  Pattern determinization should timeout
        assertTrue(e.errorMessage.includes(errDetBudgetExceededMsg));
        assertTrue(elapsed < maxRuntime,
          `elapsed ${elapsed}s, expected pattern determinization to timeout ` +
          `before query.maxRuntime = ${maxRuntime}s `);
      }
    }
  }

  return {
    setUpAll: function () {
      db._useDatabase("_system");
      try {
        db._dropDatabase(dbName);
      } catch (err) {}
      db._createDatabase(dbName);
      db._useDatabase(dbName);
      let coll = db._create("c");
      db._createView("v", "arangosearch", {
        "links": {"c": {"includeAllFields": true}}
      });
      coll.insert({ name: 'John' });
      db._query("for d in v OPTIONS { waitForSync: true } return d").toArray();
    },

    tearDownAll: function () {
      db._useDatabase("_system");
      try {
        db._dropDatabase(dbName);
      } catch (err) {}
    },

    testHarmlessWildcardStillRuns: function () {
      // A short wildcard determinizes within time budget threshold.
      const result = db._query(
          "FOR d IN v SEARCH LIKE(d.name, 'a_c%') RETURN d.name").toArray();
      assertEqual([], result);
    },

    testDeterminizationAbortedWithinSmallQueryBudget: function () {
      assertBudget(2, true);
    },

    testDeterminizationAbortedWithinLargeQueryBudget: function () {
      assertBudget(25, false);
    },

  };
}

jsunity.run(wildcardDeterminizationBudgetSuite);

return jsunity.done();
