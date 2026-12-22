/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertEqual, assertTrue */

////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
///
/// Licensed under the Business Source License 1.1 (the "License");
/// you may not use this file except in compliance with the License.
/// You may obtain a copy of the License at
///
///     https://github.com/arangodb/arangodb/blob/devel/LICENSE
///
/// Unless required by applicable law or agreed to in writing, software
/// distributed under the License is distributed on an "AS IS" BASIS,
/// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
/// See the License for the specific language governing permissions and
/// limitations under the License.
///
/// Copyright holder is ArangoDB GmbH, Cologne, Germany
///
////////////////////////////////////////////////////////////////////////////////

// LIMIT directly above an ArangoSearch / search-alias view must
// report fullCount over all matching documents, including values that remain
// in the current input row after the offset skip.

"use strict";

const jsunity = require("jsunity");
const {db} = require("@arangodb");
const isCluster = require("internal").isCluster();

function viewFullCountLimitSuite() {
  const cn = "UnitTestsViewFullCountLimit";
  const vn = "UnitTestsViewFullCountLimitView";
  const vnSorted = "UnitTestsViewFullCountLimitViewSorted";
  const docs = 3500;

  const queryView = (view, limitClause, opts = {}) => {
    const cursor = db._query(
      `FOR d IN ${view} SEARCH true OPTIONS {waitForSync: true}
       ${limitClause}
       RETURN d.k`,
      {},
      opts
    );
    return {rows: cursor.toArray(), fullCount: cursor.getExtra().stats.fullCount};
  };

  const queryViewCollect = (view, limitClause, opts = {}) => {
    const cursor = db._query(
      `FOR d IN ${view} SEARCH true OPTIONS {waitForSync: true}
       ${limitClause}
       COLLECT WITH COUNT INTO n
       RETURN n`,
      {},
      opts
    );
    return {rows: cursor.toArray(), fullCount: cursor.getExtra().stats.fullCount};
  };

  return {
    setUpAll: function () {
      if (isCluster) {
        return;
      }
      db._dropView(vnSorted);
      db._dropView(vn);
      db._drop(cn);
      const c = db._create(cn);
      let batch = [];
      for (let i = 0; i < docs; ++i) {
        batch.push({k: i});
        if (batch.length === 1000) {
          c.insert(batch);
          batch = [];
        }
      }
      if (batch.length) {
        c.insert(batch);
      }
      db._createView(vn, "arangosearch", {
        links: {[cn]: {includeAllFields: true}}
      });
      // primarySort selects the merge executor.
      db._createView(vnSorted, "arangosearch", {
        primarySort: [{field: "k", direction: "asc"}],
        links: {[cn]: {includeAllFields: true}}
      });
      db._query(
        `FOR d IN ${vn} SEARCH true OPTIONS {waitForSync: true} LIMIT 1 RETURN 1`
      );
      db._query(
        `FOR d IN ${vnSorted} SEARCH true OPTIONS {waitForSync: true} LIMIT 1 RETURN 1`
      );
    },

    tearDownAll: function () {
      if (isCluster) {
        return;
      }
      db._dropView(vnSorted);
      db._dropView(vn);
      db._drop(cn);
    },

    // LIMIT offset with zero count: fullCount must still see the remainder.
    testPlainLimitOffsetOnlyFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryView(vn, "LIMIT 3, 0", {fullCount: true});
      assertEqual([], rows);
      assertEqual(docs, fullCount);
    },

    testPlainLimitOffsetAndCountFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryView(vn, "LIMIT 3, 2", {fullCount: true});
      assertEqual(2, rows.length);
      assertEqual(docs, fullCount);
    },

    testPlainLimitThenCollectFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryViewCollect(
        vn, "LIMIT 2, 5", {fullCount: true});
      assertEqual([5], rows);
      assertEqual(docs, fullCount);
    },

    // Offset equals / exceeds a small view result set on a filtered subset.
    testPlainLimitOffsetEqualsMatchedDocs: function () {
      if (isCluster) {
        return;
      }
      // Exactly 10 docs with k < 10.
      const cursor = db._query(
        `FOR d IN ${vn} SEARCH d.k < 10 OPTIONS {waitForSync: true}
         LIMIT 10, 0
         RETURN d.k`,
        {},
        {fullCount: true}
      );
      assertEqual([], cursor.toArray());
      assertEqual(10, cursor.getExtra().stats.fullCount);
    },

    testPlainLimitOffsetBeyondMatchedDocs: function () {
      if (isCluster) {
        return;
      }
      const cursor = db._query(
        `FOR d IN ${vn} SEARCH d.k < 10 OPTIONS {waitForSync: true}
         LIMIT 20, 2
         RETURN d.k`,
        {},
        {fullCount: true}
      );
      assertEqual([], cursor.toArray());
      assertEqual(10, cursor.getExtra().stats.fullCount);
    },

    testPlainLimitOffsetZeroFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryView(vn, "LIMIT 0, 2", {fullCount: true});
      assertEqual(2, rows.length);
      assertEqual(docs, fullCount);
    },

    testPlainFullCountDisabled: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryView(vn, "LIMIT 3, 0", {});
      assertEqual([], rows);
      assertTrue(fullCount === undefined || fullCount === null);
    },

    // Merge executor (primarySort) — same contracts.
    testMergeLimitOffsetOnlyFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryView(
        vnSorted, "LIMIT 3, 0", {fullCount: true});
      assertEqual([], rows);
      assertEqual(docs, fullCount);
    },

    testMergeLimitOffsetAndCountFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryView(
        vnSorted, "LIMIT 3, 2", {fullCount: true});
      assertEqual([3, 4], rows);
      assertEqual(docs, fullCount);
    },

    testMergeLimitThenCollectFullCount: function () {
      if (isCluster) {
        return;
      }
      const {rows, fullCount} = queryViewCollect(
        vnSorted, "LIMIT 2, 5", {fullCount: true});
      assertEqual([5], rows);
      assertEqual(docs, fullCount);
    }
  };
}

jsunity.run(viewFullCountLimitSuite);
return jsunity.done();
