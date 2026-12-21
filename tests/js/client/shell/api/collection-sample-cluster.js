/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global arango, assertTrue, assertFalse, assertEqual */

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

'use strict';

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const internal = require('internal');
const isEnterprise = internal.isEnterprise();
const testDb = 'UnitTestsSampleClusterDatabase';

function sampleOk(cn, body, headers = {}) {
  const res = arango.POST_RAW(`/_api/collection/${encodeURIComponent(cn)}/sample`,
                              Object.assign({ format: 'keys' }, body), headers);
  assertEqual(200, res.code, JSON.stringify(res.parsedBody));
  assertFalse(res.parsedBody.error);
  return res.parsedBody;
}

function sortedKeys(docs) {
  return docs.map((doc) => doc._key).sort();
}

function sorted(keys) {
  return keys.slice().sort();
}

function assertNoDuplicates(keys) {
  assertEqual(keys.length, new Set(keys).size, JSON.stringify(keys));
}

function assertSamplesEveryEdgeOnce(en, expectedKeys) {
  const all = sampleOk(en, { count: 1000, seed: '1' });
  assertEqual(expectedKeys.length, all.count);
  assertEqual(expectedKeys, sorted(all.result));

  const some = sampleOk(en, { count: 10, seed: '1' });
  assertEqual(10, some.result.length);
  assertNoDuplicates(some.result);
}

function CollectionSampleShardingSuite() {
  const cn = 'UnitTestsSampleSharding';

  return {
    tearDown: function () {
      db._drop(cn);
    },

    testAllDocumentsFromAllShards: function () {
      const c = db._create(cn, { numberOfShards: 5 });
      const docs = [];
      for (let i = 0; i < 500; ++i) {
        docs.push({ _key: 'd' + i });
      }
      c.insert(docs);
      const shardsWithDocs = new Set(docs.map((doc) => c.getResponsibleShard(doc)));
      assertEqual(5, shardsWithDocs.size);

      const body = sampleOk(cn, { count: 500, seed: '3' });
      assertEqual(sortedKeys(docs), sorted(body.result));
    },

    testMoreShardsThanDocuments: function () {
      const c = db._create(cn, { numberOfShards: 8 });
      c.insert([{ _key: 'a' }, { _key: 'b' }, { _key: 'c' }]);

      assertEqual(['a', 'b', 'c'], sorted(sampleOk(cn, { count: 3, seed: '3' }).result));
      assertEqual(['a', 'b', 'c'], sorted(sampleOk(cn, { count: 10, seed: '3' }).result));

      const one = sampleOk(cn, { count: 1, seed: '3' });
      assertEqual(1, one.result.length);
    },

    testSameSeedSameResultAcrossShards: function () {
      const c = db._create(cn, { numberOfShards: 5 });
      const docs = [];
      for (let i = 0; i < 1000; ++i) {
        docs.push({ _key: 'd' + i });
      }
      c.insert(docs);
      const first = sampleOk(cn, { count: 50, seed: '77' });
      const second = sampleOk(cn, { count: 50, seed: '77' });
      assertEqual(first.result, second.result);
    },

    // A read-only stream transaction starts on a DB-Server only with the first
    // request to that server. With more shards than DB-Servers, the parallel
    // shard requests reach some leaders more than once, so every one of them
    // must find the transaction already started.
    testReadStreamTransactionWithSeveralShardsPerLeader: function () {
      const c = db._create(cn, { numberOfShards: 12 });
      const docs = [];
      for (let i = 0; i < 120; ++i) {
        docs.push({ _key: 'd' + i });
      }
      c.insert(docs);

      for (let i = 0; i < 20; ++i) {
        const trx = db._createTransaction({ collections: { read: [cn] } });
        try {
          const body = sampleOk(cn, { count: 120, seed: '5' },
                                { 'x-arango-trx-id': trx._id });
          assertEqual(sortedKeys(docs), sorted(body.result));
        } finally {
          trx.abort();
        }
      }
    },

    // The seeds are fixed, so the result is deterministic for a given
    // implementation. The bound is about six standard deviations wide.
    testPicksFollowShardSizes: function () {
      const c = db._create(cn, { numberOfShards: 4, shardKeys: ['s'] });
      const large = 'large';
      const largeShard = c.getResponsibleShard({ s: large });
      let small;
      for (let i = 0; small === undefined; ++i) {
        if (c.getResponsibleShard({ s: 'small' + i }) !== largeShard) {
          small = 'small' + i;
        }
      }

      const largeDocs = [];
      for (let i = 0; i < 900; ++i) {
        largeDocs.push({ s: large, i });
      }
      c.insert(largeDocs);
      // Collections with custom shard keys do not accept user-defined keys,
      // so the generated keys identify the documents of the small shard.
      const smallDocs = [];
      for (let i = 0; i < 100; ++i) {
        smallDocs.push({ s: small, i });
      }
      const smallKeys = new Set(c.insert(smallDocs).map((meta) => meta._key));

      const numSeeds = 500;
      let picksSmall = 0;
      for (let seed = 1; seed <= numSeeds; ++seed) {
        const body = sampleOk(cn, { count: 10, seed: String(seed) });
        assertEqual(10, body.result.length);
        assertNoDuplicates(body.result);
        picksSmall += body.result.filter((key) => smallKeys.has(key)).length;
      }
      // Expected 500 of 5000 picks, standard deviation about 21.
      assertTrue(Math.abs(picksSmall - 500) < 130, `picks from small shard: ${picksSmall}`);
    },
  };
}

function CollectionSampleEnterpriseSuite() {
  const satellite = 'UnitTestsSampleSatellite';
  const vn = 'UnitTestsSampleVertex';
  const en = 'UnitTestsSampleEdge';
  const gn = 'UnitTestsSampleGraph';

  return {
    tearDown: function () {
      db._drop(satellite);
      try {
        require('@arangodb/general-graph')._drop(gn, true);
      } catch (err) {}
      db._drop(en);
      db._drop(vn);
    },

    testSatelliteCollection: function () {
      const c = db._create(satellite, { replicationFactor: 'satellite' });
      const docs = [];
      for (let i = 0; i < 200; ++i) {
        docs.push({ _key: 'd' + i });
      }
      c.insert(docs);

      const all = sampleOk(satellite, { count: 200, seed: '1' });
      assertEqual(sortedKeys(docs), sorted(all.result));

      const some = sampleOk(satellite, { count: 20, seed: '1' });
      assertEqual(20, some.result.length);
      assertNoDuplicates(some.result);
    },

    // Edges between vertices with different smartGraphAttribute values are
    // stored twice, in the hidden _from_ and _to_ collections. The sample
    // must still return every edge exactly once.
    testSmartGraphEdgeCollection: function () {
      const graphs = require('@arangodb/smart-graph');
      graphs._create(gn, [graphs._relation(en, vn, vn)], null, { numberOfShards: 4, smartGraphAttribute: 'sga' });

      const vertices = [];
      for (let i = 0; i < 20; ++i) {
        vertices.push({ _key: `g${i % 4}:v${i}`, sga: `g${i % 4}` });
      }
      db[vn].insert(vertices);

      const edges = [];
      for (let i = 0; i < 20; ++i) {
        for (const j of [(i + 1) % 20, (i + 4) % 20]) {
          edges.push({ _from: vn + '/' + vertices[i]._key, _to: vn + '/' + vertices[j]._key });
        }
      }
      const expectedKeys = db[en].insert(edges).map((meta) => meta._key).sort();
      assertSamplesEveryEdgeOnce(en, expectedKeys);

      const vertexSample = sampleOk(vn, { count: 20, seed: '1' });
      assertEqual(sortedKeys(vertices), sorted(vertexSample.result));
    },

    // A disjoint SmartGraph has no edges between groups, so it stores every
    // edge once, in the hidden _local_ collection.
    testDisjointSmartGraphEdgeCollection: function () {
      const graphs = require('@arangodb/smart-graph');
      graphs._create(gn, [graphs._relation(en, vn, vn)], null,
                     { numberOfShards: 4, smartGraphAttribute: 'sga', isDisjoint: true });

      const vertices = [];
      for (let i = 0; i < 20; ++i) {
        vertices.push({ _key: `g${i % 4}:v${i}`, sga: `g${i % 4}` });
      }
      db[vn].insert(vertices);

      const edges = [];
      for (let i = 0; i < 20; ++i) {
        for (const j of [(i + 4) % 20, (i + 8) % 20]) {
          edges.push({ _from: vn + '/' + vertices[i]._key, _to: vn + '/' + vertices[j]._key });
        }
      }
      const expectedKeys = db[en].insert(edges).map((meta) => meta._key).sort();
      assertSamplesEveryEdgeOnce(en, expectedKeys);
    },

    // An EnterpriseGraph places vertices by their keys. Most edges connect
    // vertices on different shards and are stored twice, like the edges
    // between groups of a SmartGraph.
    testEnterpriseGraphEdgeCollection: function () {
      const graphs = require('@arangodb/enterprise-graph');
      graphs._create(gn, [graphs._relation(en, vn, vn)], null, { numberOfShards: 4, isSmart: true });

      const vertexIds = db[vn].insert(Array.from({ length: 20 }, () => ({})))
        .map((meta) => meta._id);
      const edges = [];
      for (let i = 0; i < 20; ++i) {
        for (const j of [(i + 1) % 20, (i + 4) % 20]) {
          edges.push({ _from: vertexIds[i], _to: vertexIds[j] });
        }
      }
      const expectedKeys = db[en].insert(edges).map((meta) => meta._key).sort();
      assertTrue(db._collection('_to_' + en).count() > 0,
                 'no edge is stored twice, so the test checks nothing');
      assertSamplesEveryEdgeOnce(en, expectedKeys);
    },
  };
}

db._useDatabase('_system');
try {
  db._dropDatabase(testDb);
} catch (err) {}
db._createDatabase(testDb);
db._useDatabase(testDb);
try {
  jsunity.run(CollectionSampleShardingSuite);
  if (isEnterprise) {
    jsunity.run(CollectionSampleEnterpriseSuite);
  }
} finally {
  db._useDatabase('_system');
  db._dropDatabase(testDb);
}

return jsunity.done();
