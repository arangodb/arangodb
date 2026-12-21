/*jshint globalstrict:false, strict:false */
/*global assertEqual */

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

const jsunity = require("jsunity");
const db = require("@arangodb").db;

const cn = "UnitTestsSharedShadowRowValue";
const label = "a constant string, too large to be inlined";
// one less than the DB-Server output block size (1000 rows)
const docsPerShard = 999;

// NOOPT keeps `label` out of the constant registers. It returns a pointer to
// the constant, so every row holds the same pointer. The coordinator sends
// equal pointers only once, so on the DB-Server one value is shared by both
// shadow rows (inner and outer subquery). With 999 documents on a shard, the
// inner shadow row fills the last slot of a DB-Server output block and the
// outer shadow row goes to the next block. Moving both shadow rows must not
// give the value to both blocks. NOOPT(j) keeps the inner subquery inside the
// outer one.
const query = `
  LET label = NOOPT("${label}")
  LET outer = (
    FOR j IN [1]
      LET inner = (FOR x IN ${cn} RETURN NOOPT(j))
      RETURN {n: LENGTH(inner), label})
  RETURN {label, outer: outer[0]}`;

function SharedShadowRowValueSuite() {
  return {
    setUpAll: function () {
      db._drop(cn);
      const c = db._create(cn, {numberOfShards: 2, shardKeys: ["s"]});
      // only one DB-Server receives the shadow row values, so every shard
      // needs exactly docsPerShard documents
      let shardKeyValues = {};
      for (let s = 0; Object.keys(shardKeyValues).length < 2; ++s) {
        const shard = c.getResponsibleShard({s});
        if (!shardKeyValues.hasOwnProperty(shard)) {
          shardKeyValues[shard] = s;
        }
      }
      let docs = [];
      Object.values(shardKeyValues).forEach((s) => {
        for (let k = 0; k < docsPerShard; ++k) {
          docs.push({s});
        }
      });
      c.insert(docs);
    },

    tearDownAll: function () {
      db._drop(cn);
    },

    testPlanShipsNestedShadowRowsToDBServers: function () {
      const types = db._createStatement(query).explain().plan.nodes.map((n) => n.type);
      const scatter = types.indexOf("ScatterNode");
      const subqueryStarts = types.slice(0, scatter).filter((t) => t === "SubqueryStartNode");
      assertEqual(2, subqueryStarts.length, types);
    },

    testValuesSurviveMoveOfSharedShadowRows: function () {
      // ASan reports the use-after-free on the first run; without ASan the
      // freed memory must be reused before a wrong value becomes visible
      const repetitions = 20;
      for (let i = 0; i < repetitions; ++i) {
        const result = db._query(query).toArray();
        assertEqual([{label, outer: {n: 2 * docsPerShard, label}}], result);
      }
    },
  };
}

jsunity.run(SharedShadowRowValueSuite);
return jsunity.done();
