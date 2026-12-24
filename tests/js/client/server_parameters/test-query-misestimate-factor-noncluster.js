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
const {assertEqual, assertNotEqual, assertMatch, assertTrue} = jsunity.jsUnity.assertions;
const arangodb = require('@arangodb');
const arango = arangodb.arango;
const db = arangodb.db;

const cn = "UnitTestsMisestimateFactor";
const query = `FOR doc IN ${cn} FILTER doc.value == 1 RETURN doc._key`;

if (getOptions === true) {
  return {
    'query.misestimate-factor': '10',
    'query.log-misestimates': 'true',
    // no slow query lines, only misestimate lines
    'query.slow-threshold': '1000000',
    'log.in-memory': 'true',
    'query.collection-logger-enabled': 'true',
    'query.collection-logger-include-system-database': 'true',
    'query.collection-logger-probability': '100',
    'query.collection-logger-push-interval': '250',
  };
}

function QueryMisestimateFactorSuite() {
  const lines = () => arango.GET("/_admin/log/entries?upto=warn").messages
    .filter((m) => /misestimated query:/.test(m.message));
  const slowLines = () => arango.GET("/_admin/log/entries?upto=warn").messages
    .filter((m) => /slow query: 'FOR doc IN /.test(m.message));
  const setFactor = (factor) => arango.PUT("/_api/query/properties", { misestimateFactor: factor });
  const setProperties = (props) => arango.PUT("/_api/query/properties", props);
  let startup;

  return {
    setUpAll: function () {
      startup = arango.GET("/_api/query/properties");
      db._create(cn);
      let docs = [];
      for (let i = 0; i < 1000; ++i) {
        docs.push({ value: i });
      }
      db[cn].insert(docs);
    },

    tearDownAll: function () {
      setProperties({ misestimateFactor: 10, logMisestimates: true, slowQueryThreshold: 1000000 });
      db._drop(cn);
    },

    setUp: function () {
      setProperties({ misestimateFactor: 10, logMisestimates: true, slowQueryThreshold: 1000000 });
      arango.DELETE("/_admin/log/entries");
    },

    testStartupValueIsAProperty: function () {
      assertEqual(10, startup.misestimateFactor);
      assertEqual(true, startup.logMisestimates);
    },

    testNoOwnLineWhenLoggingIsOff: function () {
      assertEqual(false, setProperties({ logMisestimates: false }).logMisestimates);
      db._query(query).toArray();
      assertEqual(0, lines().length);
    },

    testSlowLineNamesMisestimatedNodes: function () {
      setProperties({ logMisestimates: false, slowQueryThreshold: 0 });
      db._query(query).toArray();
      assertEqual(0, lines().length);
      let found = slowLines();
      assertEqual(1, found.length);
      assertMatch(new RegExp(`, misestimated: \\[\\d+ EnumerateCollectionNode ${cn} 1000/1(, |\\])`), found[0].message);
    },

    testPlanHashMatchesExplainAndProfile: function () {
      setProperties({ slowQueryThreshold: 0 });
      db._query(query).toArray();
      let found = slowLines();
      assertEqual(1, found.length);
      let m = found[0].message.match(/, planhash: ([0-9a-f]{16}), /);
      assertTrue(m !== null, found[0].message);
      let fingerprint = m[1];
      assertMatch(new RegExp(`\\], planhash: ${fingerprint}, database: `), lines()[0].message);

      let explained = arango.POST("/_api/explain", { query });
      assertEqual(fingerprint, explained.planHash);
      let profiled = db._query(query, {}, { profile: 2 }).getExtra();
      assertEqual(fingerprint, profiled.planHash);

      // another index changes the plan and its hash
      db[cn].ensureIndex({ type: "persistent", fields: ["value"], name: "fp" });
      try {
        assertNotEqual(fingerprint, arango.POST("/_api/explain", { query }).planHash);
      } finally {
        db[cn].dropIndex("fp");
      }
    },

    testPlanHashSeesTraversalIndexes: function () {
      const vn = "UnitTestsMisestimateVertices";
      const en = "UnitTestsMisestimateEdges";
      db._create(vn);
      db._createEdgeCollection(en);
      try {
        let edges = [];
        for (let i = 0; i < 2000; ++i) {
          db[vn].insert({ _key: `v${i}` });
          edges.push({ _from: `${vn}/v0`, _to: `${vn}/v${i}`, type: i % 100 === 0 ? "a" : `b${i}` });
        }
        db[en].insert(edges);
        // let the traversal use an index at depth 0
        const traversal = `FOR v, e, p IN 1..2 OUTBOUND '${vn}/v0' ${en} FILTER p.edges[0].type == 'a' RETURN v._key`;
        const fingerprint = () => arango.POST("/_api/explain", { query: traversal }).planHash;
        const executed = () => db._query(traversal, {}, { profile: 2 }).getExtra().planHash;
        let before = fingerprint();
        assertEqual(before, executed());
        db[en].ensureIndex({ type: "persistent", fields: ["_from", "type"] });
        assertNotEqual(before, fingerprint());
        assertEqual(fingerprint(), executed());
        // the same index at another depth
        assertNotEqual(fingerprint(), arango.POST("/_api/explain", { query: traversal.replace("edges[0]", "edges[1]") }).planHash);

        // a plan from the plan cache hashes the same
        setProperties({ slowQueryThreshold: 0 });
        arango.DELETE("/_admin/log/entries");
        const cachable = `FOR v, e, p IN 1..2 OUTBOUND @start ${en} FILTER p.edges[0].type == 'a' RETURN v._key`;
        const options = { optimizePlanForCaching: true, usePlanCache: true };
        db._query(cachable, { start: `${vn}/v0` }, options).toArray();
        assertTrue(db._query(cachable, { start: `${vn}/v0` }, options).hasOwnProperty("planCacheKey"));
        let hashes = arango.GET("/_admin/log/entries?upto=warn").messages
          .filter((m) => /slow query: 'FOR v, e, p IN 1\.\.2 OUTBOUND @start/.test(m.message))
          .map((m) => m.message.match(/, planhash: ([0-9a-f]{16})/)[1]);
        assertEqual(2, hashes.length);
        assertEqual(hashes[0], hashes[1]);
      } finally {
        db._drop(en);
        db._drop(vn);
      }
    },

    testSlowListEntryCarriesThePlan: function () {
      setProperties({ slowQueryThreshold: 0 });
      arango.DELETE("/_api/query/slow");
      db._query(query).toArray();
      let entry = arango.GET("/_api/query/slow").filter((e) => e.query === query)[0];
      let fingerprint = slowLines()[0].message.match(/, planhash: ([0-9a-f]{16}), /)[1];
      assertEqual(fingerprint, entry.plan.hash);
      assertTrue(Array.isArray(entry.plan.rules) && entry.plan.rules.length > 0);
      let scan = entry.plan.nodes.filter((n) => n.c === cn)[0];
      assertEqual("EnumerateCollection", scan.t);
      assertEqual(1000, scan.e);
      assertEqual(1, scan.a);
      assertTrue(scan.m);
      assertEqual(1, scan.d.length);
      assertMatch(/value/, scan.x);
      assertEqual("doc.value == 1", scan.x);
      assertTrue(entry.plan.nodes.some((n) => n.t === "Singleton" && n.m === undefined));

      db[cn].ensureIndex({ type: "persistent", fields: ["value"], name: "byValue" });
      try {
        arango.DELETE("/_api/query/slow");
        db._query(query).toArray();
        entry = arango.GET("/_api/query/slow").filter((e) => e.query === query)[0];
        let index = entry.plan.nodes.filter((n) => n.t === "Index")[0];
        assertEqual("byValue", index.ix[0].n);
        assertEqual("persistent", index.ix[0].t);
        assertEqual(["value"], index.ix[0].f);
        assertMatch(/value/, index.ixc);
      } finally {
        db[cn].dropIndex("byValue");
      }

      // without a factor, estimates only
      setProperties({ misestimateFactor: 0 });
      arango.DELETE("/_api/query/slow");
      db._query(query).toArray();
      entry = arango.GET("/_api/query/slow").filter((e) => e.query === query)[0];
      scan = entry.plan.nodes.filter((n) => n.c === cn)[0];
      assertEqual(1000, scan.e);
      assertEqual(undefined, scan.a);
    },

    testQueryLogEntryCarriesThePlan: function () {
      // not slow, logged to _queries only
      const logged = `FOR doc IN ${cn} FILTER doc.value == 2 RETURN doc._key`;
      db._query(logged).toArray();
      let entries = [];
      for (let tries = 0; tries < 200 && entries.length === 0; ++tries) {
        require('internal').sleep(0.25);
        try {
          entries = db._query(`FOR doc IN _queries FILTER doc.query == @logged RETURN doc`, { logged }).toArray();
        } catch (err) {
          // _queries appears with the first push
        }
      }
      assertEqual(1, entries.length);
      let plan = entries[0].plan;
      assertEqual(arango.POST("/_api/explain", { query: logged }).planHash, plan.hash);
      let scan = plan.nodes.filter((n) => n.c === cn)[0];
      assertEqual("EnumerateCollection", scan.t);
      assertEqual(1000, scan.e);
      assertEqual(1, scan.a);
      assertTrue(scan.m);
    },

    testSlowListEntryForViewQuery: function () {
      const vn = "UnitTestsMisestimateView";
      db[cn].ensureIndex({ type: "inverted", name: "inv", fields: ["value"] });
      try {
        db._createView(vn, "search-alias", { indexes: [{ collection: cn, index: "inv" }] });
        setProperties({ slowQueryThreshold: 0 });
        arango.DELETE("/_api/query/slow");
        const search = `FOR d IN ${vn} SEARCH d.value == 1 RETURN d._key`;
        db._query(search).toArray();
        let entry = arango.GET("/_api/query/slow").filter((e) => e.query === search)[0];
        let view = entry.plan.nodes.filter((n) => n.t === "EnumerateView")[0];
        assertEqual(undefined, view.c);
        assertTrue(view.a !== undefined);
      } finally {
        if (db._view(vn) !== null) {
          db._dropView(vn);
        }
        db[cn].dropIndex("inv");
      }
    },

    testLongTextIsCutAtACharacter: function () {
      setProperties({ slowQueryThreshold: 0 });
      // one of the two crosses the cut inside a character
      for (const name of ["\u00e4".repeat(200), "a" + "\u00e4".repeat(200)]) {
        arango.DELETE("/_api/query/slow");
        const long = `FOR doc IN ${cn} FILTER doc.\`${name}\` == 1 RETURN doc._key`;
        db._query(long).toArray();
        let entry = arango.GET("/_api/query/slow").filter((e) => e.query === long)[0];
        let texts = entry.plan.nodes.filter((n) => n.x !== undefined).map((n) => n.x);
        assertEqual(1, texts.length);
        assertMatch(/\u00e4\.\.\.$/, texts[0]);
      }
    },

    testLongValueIsCut: function () {
      setProperties({ slowQueryThreshold: 0 });
      arango.DELETE("/_api/query/slow");
      const long = `FOR doc IN ${cn} FILTER doc.name == @name RETURN doc._key`;
      db._query(long, { name: "x".repeat(100000) }).toArray();
      let entry = arango.GET("/_api/query/slow").filter((e) => e.query === long)[0];
      let texts = entry.plan.nodes.filter((n) => n.x !== undefined).map((n) => n.x);
      assertEqual(1, texts.length);
      assertMatch(/^doc\.name == "x+\.\.\.$/, texts[0]);
      assertTrue(texts[0].length <= 259);
    },

    testTextKeepsDollarInStrings: function () {
      setProperties({ slowQueryThreshold: 0 });
      arango.DELETE("/_api/query/slow");
      const dollar = `FOR doc IN ${cn} FILTER doc.name == "$0" RETURN doc._key`;
      db._query(dollar).toArray();
      let entry = arango.GET("/_api/query/slow").filter((e) => e.query === dollar)[0];
      let texts = entry.plan.nodes.filter((n) => n.x !== undefined).map((n) => n.x);
      assertEqual(['doc.name == "$0"'], texts);
    },

    testSlowListEntryWithoutBindVarsHasNoTexts: function () {
      setProperties({ slowQueryThreshold: 0, trackBindVars: false });
      try {
        arango.DELETE("/_api/query/slow");
        db._query(query).toArray();
        let entry = arango.GET("/_api/query/slow").filter((e) => e.query === query)[0];
        assertTrue(entry.plan.nodes.length > 0);
        assertTrue(entry.plan.nodes.every((n) => n.x === undefined && n.ixc === undefined));
      } finally {
        setProperties({ trackBindVars: true });
      }
    },

    testSlowLineWithoutFactorHasNoNodes: function () {
      setProperties({ misestimateFactor: 0, slowQueryThreshold: 0 });
      db._query(query).toArray();
      let found = slowLines();
      assertEqual(1, found.length);
      assertEqual(-1, found[0].message.indexOf('misestimated'));
    },

    testMisestimatedQueryIsLogged: function () {
      // 1 of 1000 documents passes
      db._query(query).toArray();

      let found = lines();
      assertEqual(1, found.length);
      let message = found[0].message;
      // the ReturnNode is reported too, unmarked
      assertMatch(new RegExp(`misestimated query: \\[\\d+ EnumerateCollectionNode ${cn} 1000/1(, |\\])`), message);
      assertMatch(/, database: _system, /, message);
      assertMatch(/, query: 'FOR doc IN /, message);
      assertEqual(-1, message.indexOf(' limited'));
    },

    testUnderestimateIsLogged: function () {
      // a list the optimizer cannot fold is estimated at 100 items
      db._query("FOR i IN NOOPT(RANGE(1, 5000)) RETURN i").toArray();
      let found = lines();
      assertEqual(1, found.length);
      assertMatch(/misestimated query: \[\d+ EnumerateListNode 100\/5000(, |\])/, found[0].message);
    },

    testLimitNotReachedIsNotMarked: function () {
      db._query(`FOR doc IN ${cn} FILTER doc.value == 1 LIMIT 10000 RETURN doc._key`).toArray();
      let found = lines();
      assertEqual(1, found.length);
      assertMatch(new RegExp(`\\d+ (EnumerateCollectionNode|IndexNode) ${cn} 1000/1[,\\]]`), found[0].message);
      assertEqual(-1, found[0].message.indexOf("limited"));
    },

    testLimitInSubqueryDoesNotMarkOuterScan: function () {
      db._query(`FOR doc IN ${cn} FILTER doc.value == 1 LET k = (FOR x IN 1..5 LIMIT 1 RETURN x) RETURN k`).toArray();
      let found = lines();
      assertEqual(1, found.length);
      assertMatch(new RegExp(`(EnumerateCollectionNode|IndexNode) ${cn} 1000/1[,\\]]`), found[0].message);
      assertEqual(-1, found[0].message.indexOf("limited"));
    },

    testOuterLimitDoesNotMarkSubqueryScan: function () {
      db._query(`LET k = (FOR doc IN ${cn} FILTER doc.value == 1 RETURN doc._key) FILTER LENGTH(k) > 0 LIMIT 1 RETURN k`).toArray();
      let found = lines();
      assertEqual(1, found.length);
      assertMatch(new RegExp(`(EnumerateCollectionNode|IndexNode) ${cn} 1000/1[,\\]]`), found[0].message);
      assertEqual(-1, found[0].message.indexOf("limited"));
    },

    testLimitNotReachedPerSubqueryRunIsNotMarked: function () {
      db._query(`FOR i IN 0..99 LET k = (FOR doc IN ${cn} FILTER doc.value == i LIMIT 10 RETURN doc._key) RETURN k`).toArray();
      let found = lines();
      assertEqual(1, found.length);
      assertMatch(new RegExp(`(EnumerateCollectionNode|IndexNode) ${cn} \\d+/100[,\\]]`), found[0].message);
      assertEqual(-1, found[0].message.indexOf("limited"));
    },

    testLimitIsLoggedWithMark: function () {
      // the estimate ignores the LIMIT, the scan stops after 1 document
      db._query(`FOR doc IN ${cn} LIMIT 1 RETURN doc._key`).toArray();
      let found = lines();
      assertEqual(1, found.length);
      // the scan may be an IndexNode, the mark comes from the LIMIT above it
      assertMatch(new RegExp(`misestimated query: \\[\\d+ (EnumerateCollectionNode|IndexNode) ${cn} 1000/1 limited\\]`), found[0].message);

      arango.DELETE("/_admin/log/entries");
      db._query(`FOR x IN 1..100 LIMIT 1 LET k = (FOR doc IN ${cn} RETURN doc._key) RETURN LENGTH(k)`).toArray();
      found = lines();
      assertEqual(1, found.length);
      assertMatch(/misestimated query: \[\d+ EnumerateListNode 100\/1 limited\]/, found[0].message);
    },

    testSortDescLimitOverCompoundIndexIsLoggedWithMark: function () {
      const cn2 = "UnitTestsMisestimateFactorSort";
      db._create(cn2);
      try {
        let docs = [];
        for (let i = 0; i < 1000; ++i) {
          docs.push({ value: i, other: i });
        }
        db[cn2].insert(docs);
        db[cn2].ensureIndex({ type: "persistent", fields: ["value", "other"] });

        // the SORT becomes an IndexNode directly under the LIMIT
        db._query(`FOR d IN ${cn2} FILTER d.value IN 1..1000 SORT d.value DESC LIMIT 10 RETURN d.value`).toArray();
        let found = lines();
        assertEqual(1, found.length);
        assertMatch(new RegExp(`misestimated query: \\[\\d+ IndexNode ${cn2} 450/10 limited\\]`), found[0].message);
      } finally {
        db._drop(cn2);
      }
    },

    testNoLineWhenSwitchedOffAtRuntime: function () {
      assertEqual(0, setFactor(0).misestimateFactor);
      db._query(query).toArray();
      assertEqual(0, lines().length);
    },

    testNoLineWithinTheFactor: function () {
      // 1000 estimated, 1 produced is within a factor of 2000
      setFactor(2000);
      db._query(query).toArray();
      assertEqual(0, lines().length);
    },

    testFactorOfOneOrLessIsRefused: function () {
      let res = arango.PUT("/_api/query/properties", { misestimateFactor: 0.5 });
      assertEqual(400, res.code);
      res = arango.PUT("/_api/query/properties", { misestimateFactor: 1 });
      assertEqual(400, res.code);
      assertEqual(10, arango.GET("/_api/query/properties").misestimateFactor);
    },
  };
}

jsunity.run(QueryMisestimateFactorSuite);
return jsunity.done();
