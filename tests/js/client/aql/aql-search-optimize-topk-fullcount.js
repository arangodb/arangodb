/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertEqual, assertTrue, assertFalse */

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
const isEnterprise = require("internal").isEnterprise();

function optimizeTopKFullCountTestSuite() {
  const cn = "UnitTestsTopKFullCount";
  const topk = "UnitTestsTopKFullCountView";
  const plain = "UnitTestsTopKFullCountPlainView";
  const total = 2000;
  let c;

  return {
    setUpAll: function () {
      try { db._drop(cn); } catch (err) {}
      try { db._dropView(topk); } catch (err) {}
      try { db._dropView(plain); } catch (err) {}
      c = db._create(cn);
      const filler = Array.from({length: 20}, (_, j) => "filler" + j).join(" ");
      let docs = [];
      for (let k = 0; k < total; ++k) {
        docs.push({k, t: k % 100 === 0 ? "common rare" : "common " + filler});
      }
      c.insert(docs);
      const link = {links: {[cn]: {fields: {t: {analyzers: ["text_en"]}}}}};
      db._createView(topk, "arangosearch", Object.assign({
        optimizeTopK: ["BM25(@doc) DESC"]
      }, link));
      db._createView(plain, "arangosearch", link);
    },

    tearDownAll: function () {
      try { db._dropView(topk); } catch (err) {}
      try { db._dropView(plain); } catch (err) {}
      try { db._drop(cn); } catch (err) {}
    },

    // LIMIT above the 1000 batch size used to enable WAND on the first
    // soft-limit call and then report only the documents WAND visited.
    testFullCountAboveBatchSize: function () {
      const query = (view, limit) =>
        `FOR d IN ${view} SEARCH ANALYZER(d.t == 'common', 'text_en') ` +
        `OPTIONS {waitForSync: true} SORT BM25(d) DESC LIMIT ${limit} RETURN d.k`;
      for (const limit of ["0, 1000", "0, 1001", "0, 1500"]) {
        for (const view of [topk, plain]) {
          const cursor = db._query(query(view, limit), {}, {fullCount: true});
          const rows = cursor.toArray();
          assertEqual(Number(limit.split(",")[1]), rows.length, view + " LIMIT " + limit);
          assertEqual(c.count(), cursor.getExtra().stats.fullCount, view + " LIMIT " + limit);
          const warnings = cursor.getExtra().warnings || [];
          const disabled = warnings.some((warning) =>
            warning.message.indexOf("optimizeTopK") !== -1);
          if (view === topk) {
            assertTrue(disabled, JSON.stringify(warnings));
          } else {
            assertFalse(disabled, JSON.stringify(warnings));
          }
        }
      }
    },

    testOptimizeTopKStaysEnabledWithoutFullCount: function () {
      const query =
        `FOR d IN ${topk} SEARCH ANALYZER(d.t == 'common', 'text_en') ` +
        `OPTIONS {waitForSync: true} SORT BM25(d) DESC LIMIT 10 RETURN d.k`;
      const cursor = db._query(query);
      const warnings = cursor.getExtra().warnings || [];
      const disabled = warnings.some((warning) =>
        warning.message.indexOf("optimizeTopK") !== -1);
      assertFalse(disabled, JSON.stringify(warnings));
    },
  };
}

if (isEnterprise) {
  jsunity.run(optimizeTopKFullCountTestSuite);
}
return jsunity.done();
