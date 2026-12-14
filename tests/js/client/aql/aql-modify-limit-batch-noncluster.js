/*jshint globalstrict:false, strict:false, sub: true, maxlen: 500 */
/*global assertEqual, fail */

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

// ModificationExecutor must not discard unconsumed rows from the
// current input range when a 1000-operation batch fills during FASTFORWARD /
// fullCount skip after LIMIT.
//
// with ignoreErrors, LIMIT offset must count AQL output rows
// (including ignored failures that still CopyRow when silent), not only
// successful writes.

const db = require("@arangodb").db;
const jsunity = require("jsunity");
const errors = require("@arangodb").errors;

function modificationLimitBatchSuite() {
  const cn = "UnitTestsModifyLimitBatch";

  const runInsertLimit = (n) => {
    db._drop(cn);
    const c = db._create(cn);
    const result = db._query(
      `FOR i IN 1..${n} INSERT { i } INTO ${cn} LIMIT 1 RETURN i`
    ).toArray();
    assertEqual([1], result, `n=${n}`);
    assertEqual(n, c.count(), `n=${n}`);
    return c;
  };

  const runDuplicateKeyInsert = (limitClause, queryOptions = {}) => {
    db._drop(cn);
    const c = db._create(cn);
    const cursor = db._query(
      `FOR i IN 0..9
         INSERT { _key: TO_STRING(i % 5) } INTO ${cn}
         OPTIONS { ignoreErrors: true }
         ${limitClause}
         RETURN i`,
      {},
      queryOptions
    );
    return { c, cursor, result: cursor.toArray() };
  };

  // Collection starts with keys 0..4; REMOVE tries 0..9 so five succeed
  // and five are ignored (document not found).
  const runRemoveMissingKeys = (limitClause, queryOptions = {}) => {
    db._drop(cn);
    const c = db._create(cn);
    for (let i = 0; i < 5; ++i) {
      c.insert({ _key: String(i) });
    }
    const cursor = db._query(
      `FOR i IN 0..9
         REMOVE TO_STRING(i) IN ${cn}
         OPTIONS { ignoreErrors: true }
         ${limitClause}
         RETURN i`,
      {},
      queryOptions
    );
    return { c, cursor, result: cursor.toArray() };
  };

  return {
    tearDown: function () {
      db._drop(cn);
    },

    // More than one full batch
    testInsertLimit1002: function () {
      runInsertLimit(1002);
    },

    // Exactly one full batch
    testInsertLimit1000: function () {
      runInsertLimit(1000);
    },

    // More than two full batch
    testInsertLimit2002: function () {
      runInsertLimit(2002);
    },

    // Boundary values around the batch size
    testInsertLimitBoundaries: function () {
      for (const n of [999, 1000, 1001, 1002]) {
        runInsertLimit(n);
      }
    },

  
    // Exercise the batch-boundary scenario with LIMIT 2.
    // With a batch size of 1000 and 1002 input rows, PRODUCE processes the
    // first 2 rows, while the remaining rows must be handled through
    // FASTFORWARD across the input ranges. The final range arrives with
    // upstream state DONE, and execution must complete without attempting
    // an unnecessary upstream fetch or losing buffered modification input.
    testInsertLimit2AtBatchBoundary: function () {
      db._drop(cn);
      const c = db._create(cn);
      const result = db._query(
        `FOR i IN 1..1002 INSERT { i } INTO ${cn} LIMIT 2 RETURN i`
      ).toArray();
      assertEqual([1, 2], result);
      assertEqual(1002, c.count());
    },

    testInsertLimit3AtBatchBoundary: function () {
      db._drop(cn);
      const c = db._create(cn);
      const result = db._query(
        `FOR i IN 1..1002 INSERT { i } INTO ${cn} LIMIT 3 RETURN i`
      ).toArray();
      assertEqual([1, 2, 3], result);
      assertEqual(1002, c.count());
    },

    testInsertLimit4AtBatchBoundary: function () {
      db._drop(cn);
      const c = db._create(cn);
      const result = db._query(
        `FOR i IN 1..1002 INSERT { i } INTO ${cn} LIMIT 4 RETURN i`
      ).toArray();
      assertEqual([1, 2, 3, 4], result);
      assertEqual(1002, c.count());
    },

    // No LIMIT, and small input
    testInsertNoLimitAboveBatch: function () {
      db._drop(cn);
      const c = db._create(cn);
      const result = db._query(
        `FOR i IN 1..1002 INSERT { i } INTO ${cn} RETURN i`
      ).toArray();
      assertEqual(1002, result.length);
      assertEqual(1002, c.count());
    },

    testInsertLimitSmall: function () {
      runInsertLimit(10);
    },

    // UPDATE / REPLACE / REMOVE with LIMIT past a batch boundary
    testUpdateLimit1002: function () {
      db._drop(cn);
      const c = db._create(cn);
      let docs = [];
      for (let i = 1; i <= 1002; ++i) {
        docs.push({ _key: "k" + i, v: 0 });
      }
      c.insert(docs);

      const result = db._query(
        `FOR d IN ${cn}
         UPDATE d WITH { v: 1 } IN ${cn}
         LIMIT 1
         RETURN OLD._key`
      ).toArray();
      assertEqual(1, result.length);
      assertEqual(1002, c.byExample({ v: 1 }).toArray().length);
    },

    testReplaceLimit1002: function () {
      db._drop(cn);
      const c = db._create(cn);
      let docs = [];
      for (let i = 1; i <= 1002; ++i) {
        docs.push({ _key: "k" + i, v: 0 });
      }
      c.insert(docs);

      const result = db._query(
        `FOR d IN ${cn}
         REPLACE d WITH { v: 1 } IN ${cn}
         LIMIT 1
         RETURN OLD._key`
      ).toArray();
      assertEqual(1, result.length);
      assertEqual(1002, c.byExample({ v: 1 }).toArray().length);
    },

    testRemoveLimit1002: function () {
      db._drop(cn);
      const c = db._create(cn);
      let docs = [];
      for (let i = 1; i <= 1002; ++i) {
        docs.push({ _key: "k" + i });
      }
      c.insert(docs);

      const result = db._query(
        `FOR d IN ${cn}
         REMOVE d IN ${cn}
         LIMIT 1
         RETURN OLD._key`
      ).toArray();
      assertEqual(1, result.length);
      assertEqual(0, c.count());
    },

    // The FullCount / FASTFORWARD path
    testInsertLimitFullCount1002: function () {
      db._drop(cn);
      const c = db._create(cn);
      const cursor = db._query(
        `FOR i IN 1..1002 INSERT { i } INTO ${cn} LIMIT 1 RETURN i`,
        {},
        { fullCount: true }
      );
      assertEqual([1], cursor.toArray());
      assertEqual(1002, c.count());
      assertEqual(1002, cursor.getExtra().stats.fullCount);
    },

    testInsertLimitFullCount2002: function () {
      db._drop(cn);
      const c = db._create(cn);
      const cursor = db._query(
        `FOR i IN 1..2002 INSERT { i } INTO ${cn} LIMIT 1 RETURN i`,
        {},
        { fullCount: true }
      );
      assertEqual([1], cursor.toArray());
      assertEqual(2002, c.count());
      assertEqual(2002, cursor.getExtra().stats.fullCount);
    },

    // Test offset counts consumed input rows, not just successful database writes.
    testInsertIgnoreErrorsLimitOffset: function () {
      const { c, cursor, result } = runDuplicateKeyInsert("LIMIT 6, 2");
      assertEqual([6, 7], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },
    
    // LIMIT without offset — all ten ops still run.
    testInsertIgnoreErrorsLimitCountOnly: function () {
      const { c, cursor, result } = runDuplicateKeyInsert("LIMIT 2");
      assertEqual([0, 1], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    // Offset crosses the success/ignored boundary.
    testInsertIgnoreErrorsLimitOffsetAcrossBoundary: function () {
      const { c, result } = runDuplicateKeyInsert("LIMIT 4, 3");
      assertEqual([4, 5, 6], result);
      assertEqual(5, c.count());
    },

    // Offset larger than the number of successful writes.
    testInsertIgnoreErrorsLimitOffsetPastSuccessfulWrites: function () {
      const { c, result } = runDuplicateKeyInsert("LIMIT 8, 2");
      assertEqual([8, 9], result);
      assertEqual(5, c.count());
    },
    // All operations fail with ignoreErrors.
    testInsertIgnoreErrorsAllFailWithLimit: function () {
      db._drop(cn);
      const c = db._create(cn);
      for (let i = 0; i < 5; ++i) {
        c.insert({ _key: String(i) });
      }
      const cursor = db._query(
        `FOR i IN 0..9
           INSERT { _key: TO_STRING(i % 5) } INTO ${cn}
           OPTIONS { ignoreErrors: true }
           LIMIT 6, 2
           RETURN i`
      );
      assertEqual([6, 7], cursor.toArray());
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(0, stats.writesExecuted);
      assertEqual(10, stats.writesIgnored);
    },

    // Without ignoreErrors, duplicate keys still error.
    testInsertDuplicateKeyWithoutIgnoreErrors: function () {
      db._drop(cn);
      db._create(cn);
      try {
        db._query(
          `FOR i IN 0..9
             INSERT { _key: TO_STRING(i % 5) } INTO ${cn}
             LIMIT 6, 2
             RETURN i`
        ).toArray();
        fail();
      } catch (err) {
        assertEqual(errors.ERROR_ARANGO_UNIQUE_CONSTRAINT_VIOLATED.code, err.errorNum);
      }
    },

    // Control: without LIMIT, ignoreErrors returns every input index.
    testInsertIgnoreErrorsNoLimit: function () {
      const { c, result } = runDuplicateKeyInsert("");
      assertEqual([0, 1, 2, 3, 4, 5, 6, 7, 8, 9], result);
      assertEqual(5, c.count());
    },

    // Offset entirely within the successful writes.
    // LIMIT 2 without an offset is covered above; this is LIMIT 2, 3.
    testInsertIgnoreErrorsLimitOffsetWithinSuccessful: function () {
      const { c, cursor, result } = runDuplicateKeyInsert("LIMIT 2, 3");
      assertEqual([2, 3, 4], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    // offset starts immediately after successful writes.
    testInsertIgnoreErrorsLimitOffsetAtSuccessfulBoundary: function () {
      const { c, cursor, result } = runDuplicateKeyInsert("LIMIT 5, 2");
      assertEqual([5, 6], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    // offset beyond the total number of input rows.
    testInsertIgnoreErrorsLimitOffsetBeyondInput: function () {
      const { c, cursor, result } = runDuplicateKeyInsert("LIMIT 12, 2");
      assertEqual([], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    // fullCount must count ignored modification rows as well.
    testRemoveIgnoreErrorsLimitOffsetFullCount: function () {
      const { c, cursor, result } = runRemoveMissingKeys(
        "LIMIT 2, 3",
        { fullCount: true }
      );
      assertEqual([2, 3, 4], result);
      assertEqual(0, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(10, stats.fullCount);
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    testRemoveIgnoreErrorsNoLimitFullCount: function () {
      const { c, cursor, result } = runRemoveMissingKeys(
        "",
        { fullCount: true }
      );
      assertEqual([0, 1, 2, 3, 4, 5, 6, 7, 8, 9], result);
      assertEqual(0, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(10, stats.fullCount);
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    testInsertIgnoreErrorsLimitOffsetFullCount: function () {
      const { c, cursor, result } = runDuplicateKeyInsert(
        "LIMIT 2, 3",
        { fullCount: true }
      );
      assertEqual([2, 3, 4], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(10, stats.fullCount);
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    },

    testInsertIgnoreErrorsLimitOffsetPastWritesFullCount: function () {
      const { c, cursor, result } = runDuplicateKeyInsert(
        "LIMIT 8, 5",
        { fullCount: true }
      );
      assertEqual([8, 9], result);
      assertEqual(5, c.count());
      const stats = cursor.getExtra().stats;
      assertEqual(10, stats.fullCount);
      assertEqual(5, stats.writesExecuted);
      assertEqual(5, stats.writesIgnored);
    }
  };
}

jsunity.run(modificationLimitBatchSuite);
return jsunity.done();
