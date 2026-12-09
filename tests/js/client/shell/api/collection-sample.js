/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global arango, assertTrue, assertFalse, assertEqual, assertNotEqual */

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

'use strict';

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const errors = arangodb.errors;
const internal = require('internal');
const { deriveTestSuite } = require('@arangodb/test-helper');

// The single-server run ignores numberOfShards, so the same suites also
// cover the multi-shard path in the cluster run.
const collectionOptions = { numberOfShards: 3 };

const testDb = 'UnitTestsSampleDatabase';

function sampleUrl(cn) {
  return `/_db/${encodeURIComponent(db._name())}/_api/collection/${encodeURIComponent(cn)}/sample`;
}

function sample(cn, body, headers = {}) {
  return arango.POST_RAW(sampleUrl(cn), body, headers);
}

function sampleOk(cn, body, headers = {}) {
  const res = sample(cn, Object.assign({ format: 'keys' }, body), headers);
  assertEqual(200, res.code, JSON.stringify(res.parsedBody));
  assertFalse(res.parsedBody.error);
  return res.parsedBody;
}

function assertNoDuplicates(keys) {
  assertEqual(keys.length, new Set(keys).size, JSON.stringify(keys));
}

function assertBadParameter(res) {
  assertEqual(400, res.code, JSON.stringify(res.parsedBody));
  assertTrue(res.parsedBody.error);
  assertEqual(errors.ERROR_BAD_PARAMETER.code, res.parsedBody.errorNum);
}

function insertKeyed(cn, prefix, n) {
  const docs = [];
  for (let i = 0; i < n; ++i) {
    docs.push({ _key: prefix + i, value: i, payload: { nested: [prefix, i] } });
  }
  db[cn].insert(docs);
}

function CollectionSampleValidationSuite() {
  const cn = 'UnitTestsSampleValidation';

  return {
    setUpAll: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'd', 10);
    },

    tearDownAll: function () {
      db._drop(cn);
    },

    testBodyNotAnObject: function () {
      assertBadParameter(sample(cn, []));
      assertBadParameter(sample(cn, [{ count: 1 }]));
      assertBadParameter(sample(cn, JSON.stringify('count')));
      assertBadParameter(sample(cn, '42'));
    },

    testBodyNotJson: function () {
      const res = sample(cn, 'count');
      assertEqual(400, res.code, JSON.stringify(res.parsedBody));
      assertEqual(errors.ERROR_HTTP_CORRUPTED_JSON.code, res.parsedBody.errorNum);
    },

    testEmptyBody: function () {
      assertBadParameter(sample(cn, ''));
      assertBadParameter(sample(cn, {}));
    },

    testUnknownAttributes: function () {
      const bodies = [
        { format: 'keys', count: 1, limit: 1 },
        { format: 'keys', count: 1, seed: '1', seeed: '2' },
        { format: 'keys', count: 1, Count: 2 },
        { format: 'keys', count: 1, seed: '1', options: {} },
      ];
      for (const body of bodies) {
        const res = sample(cn, body);
        assertBadParameter(res);
        const unknown = Object.keys(body).find((key) => !['format', 'count', 'seed'].includes(key));
        assertTrue(res.parsedBody.errorMessage.includes(`'${unknown}'`),
                   JSON.stringify(res.parsedBody));
      }
    },

    // Attribute names are case-sensitive. A misspelled required attribute is
    // reported as missing, because required attributes are checked first.
    testMisspelledRequiredAttribute: function () {
      const cases = [
        [{ format: 'keys', Count: 1 }, 'count'],
        [{ count: 1, Format: 'keys' }, 'format'],
      ];
      for (const [body, missing] of cases) {
        const res = sample(cn, body);
        assertBadParameter(res);
        assertTrue(res.parsedBody.errorMessage.includes(`'${missing}'`),
                   JSON.stringify(res.parsedBody));
      }
    },

    testMissingFormat: function () {
      assertBadParameter(sample(cn, { count: 1 }));
      assertBadParameter(sample(cn, { count: 1, seed: '1' }));
    },

    // "documents" and projection objects are planned. Until they exist they
    // must be rejected, so that clients cannot depend on any other behavior.
    testInvalidFormat: function () {
      const invalidFormats = [
        'documents', { projections: ['value'] }, 'Keys', 'key', '',
        null, true, 1, ['keys'], {},
      ];
      for (const format of invalidFormats) {
        assertBadParameter(sample(cn, { format, count: 1 }));
      }
    },

    testInvalidCount: function () {
      for (const count of [-1, '10', null, true, [10], { n: 10 }]) {
        assertBadParameter(sample(cn, { format: 'keys', count }));
      }
    },

    testCountAboveDefaultMaximum: function () {
      assertBadParameter(sample(cn, { format: 'keys', count: Number.MAX_SAFE_INTEGER }));
    },

    testInvalidSeed: function () {
      const invalidSeeds = [
        'abc', '', '-1', '1.5', ' 1', '0x10',
        '18446744073709551616',
        42, -1, 1.5, true, [1], { seed: 1 },
      ];
      for (const seed of invalidSeeds) {
        assertBadParameter(sample(cn, { format: 'keys', count: 1, seed }));
      }
    },

    testInvalidShuffle: function () {
      for (const shuffle of ['false', 0, 1, [true], {}]) {
        assertBadParameter(sample(cn, { format: 'keys', method: 'reservoir', count: 1, shuffle }));
      }
    },

    testShuffleOnlyAppliesToReservoir: function () {
      for (const body of [{ shuffle: true }, { shuffle: false }, { method: 'bottomK', shuffle: true }]) {
        const res = sample(cn, Object.assign({ format: 'keys', count: 1 }, body));
        assertBadParameter(res);
        assertTrue(res.parsedBody.errorMessage.includes("only applies to method 'reservoir'"),
                   res.parsedBody.errorMessage);
      }
    },

    testInvalidMethod: function () {
      for (const method of ['BottomK', 'random', 1, null, true, ['bottomK']]) {
        assertBadParameter(sample(cn, { format: 'keys', count: 1, method }));
      }
    },

    testNullSeedDrawsSeed: function () {
      const body = sampleOk(cn, { count: 3, seed: null });
      assertTrue(/^[0-9]+$/.test(body.seed), body.seed);
      const again = sampleOk(cn, { count: 3, seed: body.seed });
      assertEqual(body.result, again.result);
    },

    testSeedBoundaryValues: function () {
      for (const seed of ['0', '18446744073709551615']) {
        const body = sampleOk(cn, { count: 3, seed });
        assertEqual(seed, body.seed);
        assertEqual(3, body.result.length);
      }
    },

    testFractionalCountIsTruncated: function () {
      const body = sampleOk(cn, { count: 1.5, seed: '42' });
      assertEqual(1, body.count);
      assertEqual(1, body.result.length);
    },

    testOtherMethodsAreNotAllowed: function () {
      const url = sampleUrl(cn);
      const responses = [
        arango.GET_RAW(url),
        arango.PUT_RAW(url, { format: 'keys', count: 1 }),
        arango.PATCH_RAW(url, { format: 'keys', count: 1 }),
        arango.DELETE_RAW(url),
      ];
      for (const res of responses) {
        assertEqual(405, res.code, JSON.stringify(res.parsedBody));
        assertEqual(errors.ERROR_HTTP_METHOD_NOT_ALLOWED.code, res.parsedBody.errorNum);
        assertEqual('POST', res.headers.allow);
      }
    },

    testUnknownCollection: function () {
      const res = sample('UnitTestsSampleDoesNotExist', { format: 'keys', count: 1 });
      assertEqual(404, res.code);
      assertEqual(errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND.code, res.parsedBody.errorNum);
    },

    testViewInsteadOfCollection: function () {
      const vn = 'UnitTestsSampleView';
      db._dropView(vn);
      db._createView(vn, 'arangosearch', {});
      try {
        const res = sample(vn, { format: 'keys', count: 1 });
        assertEqual(404, res.code);
        assertEqual(errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND.code, res.parsedBody.errorNum);
      } finally {
        db._dropView(vn);
      }
    },
  };
}

function CollectionSampleResultsSuite(method) {
  const cn = 'UnitTestsSampleResults';

  return {
    setUp: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
    },

    tearDown: function () {
      db._drop(cn);
    },

    testEmptyCollection: function () {
      const body = sampleOk(cn, { method, count: 10 });
      assertEqual([], body.result);
      assertEqual(0, body.count);
    },

    testCountZero: function () {
      insertKeyed(cn, 'd', 10);
      const body = sampleOk(cn, { method, count: 0 });
      assertEqual([], body.result);
      assertEqual(0, body.count);
      assertEqual('string', typeof body.seed);
    },

    testResponseShape: function () {
      insertKeyed(cn, 'd', 10);
      const body = sampleOk(cn, { method, count: 4 });
      assertTrue(Array.isArray(body.result));
      assertEqual(body.result.length, body.count);
      assertEqual('string', typeof body.seed);
      assertTrue(/^[0-9]+$/.test(body.seed), body.seed);
      body.result.forEach((key) => {
        assertEqual('string', typeof key, JSON.stringify(body.result));
      });
    },

    testFewerThanAvailable: function () {
      insertKeyed(cn, 'd', 100);
      const body = sampleOk(cn, { method, count: 10, seed: '7' });
      assertEqual(10, body.result.length);
      assertNoDuplicates(body.result);
    },

    testReturnsExistingKeys: function () {
      insertKeyed(cn, 'd', 100);
      const body = sampleOk(cn, { method, count: 20, seed: '7' });
      body.result.forEach((key) => {
        assertTrue(db[cn].exists(key) !== false, key);
      });
    },

    testExactlyAllDocuments: function () {
      insertKeyed(cn, 'd', 50);
      const body = sampleOk(cn, { method, count: 50, seed: '7' });
      assertEqual(db[cn].toArray().map((d) => d._key).sort(), body.result.slice().sort());
    },

    testMoreThanAvailable: function () {
      insertKeyed(cn, 'd', 50);
      const body = sampleOk(cn, { method, count: 1000, seed: '7' });
      assertEqual(50, body.count);
      assertEqual(db[cn].toArray().map((d) => d._key).sort(), body.result.slice().sort());
    },

    testRemovedDocumentsAreNeverReturned: function () {
      insertKeyed(cn, 'd', 100);
      const removed = [];
      for (let i = 0; i < 100; i += 2) {
        removed.push('d' + i);
      }
      db[cn].remove(removed);
      const expected = [];
      for (let i = 1; i < 100; i += 2) {
        expected.push('d' + i);
      }
      const body = sampleOk(cn, { method, count: 100, seed: '7' });
      assertEqual(expected.sort(), body.result.slice().sort());
    },
  };
}

function CollectionSampleReproducibilitySuite() {
  const cn = 'UnitTestsSampleRepro';
  const otherCn = 'UnitTestsSampleReproOther';

  return {
    setUpAll: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'd', 1000);
    },

    tearDownAll: function () {
      db._drop(cn);
      db._drop(otherCn);
    },

    testSameSeedSameResult: function () {
      const first = sampleOk(cn, { count: 25, seed: '12345' });
      const second = sampleOk(cn, { count: 25, seed: '12345' });
      assertEqual(first.result, second.result);
    },

    testReturnedSeedReproducesResult: function () {
      const first = sampleOk(cn, { count: 25 });
      const second = sampleOk(cn, { count: 25, seed: first.seed });
      assertEqual(first.seed, second.seed);
      assertEqual(first.result, second.result);
    },

    // The shuffle draws after all other draws, so it only changes the order.
    testReservoirShuffleOnlyChangesOrder: function () {
      const reservoir = { method: 'reservoir', count: 25, seed: '12345' };
      const shuffled = sampleOk(cn, reservoir);
      const unshuffled = sampleOk(cn, Object.assign({ shuffle: false }, reservoir));
      assertEqual(shuffled.result.slice().sort(), unshuffled.result.slice().sort());
      assertNotEqual(shuffled.result, unshuffled.result);
      assertEqual(unshuffled.result, sampleOk(cn, Object.assign({ shuffle: false }, reservoir)).result);
    },

    testMethodsSelectDifferentSamples: function () {
      const bottomK = sampleOk(cn, { method: 'bottomK', count: 25, seed: '12345' });
      const reservoir = sampleOk(cn, { method: 'reservoir', count: 25, seed: '12345' });
      assertNotEqual(bottomK.result.slice().sort(), reservoir.result.slice().sort());
    },

    testWritesToOtherCollectionDoNotChangeResult: function () {
      db._drop(otherCn);
      db._create(otherCn, collectionOptions);
      const before = sampleOk(cn, { count: 25, seed: '99' });
      insertKeyed(otherCn, 'x', 500);
      db[otherCn].remove(['x1', 'x2', 'x3']);
      const after = sampleOk(cn, { count: 25, seed: '99' });
      assertEqual(before.result, after.result);
    },
  };
}

// The seeds are fixed, so each statistical test is deterministic: it either
// always passes or always fails for a given implementation. The bounds are
// several standard deviations wide so that a correct implementation cannot
// fail because of an unlucky fixed seed range.
function CollectionSampleDistributionSuite(method) {
  const cn = 'UnitTestsSampleDistribution';
  const n = 100;
  const k = 10;
  const numSeeds = 1000;

  function pickCounts() {
    const counts = {};
    for (let seed = 1; seed <= numSeeds; ++seed) {
      const body = sampleOk(cn, { method, count: k, seed: String(seed) });
      assertEqual(k, body.result.length);
      assertNoDuplicates(body.result);
      body.result.forEach((key) => {
        counts[key] = (counts[key] || 0) + 1;
      });
    }
    return counts;
  }

  return {
    tearDown: function () {
      db._drop(cn);
    },

    testUniformOverDocuments: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'd', n);

      const counts = pickCounts();
      const expected = numSeeds * k / n;
      let chiSquared = 0;
      for (let i = 0; i < n; ++i) {
        const observed = counts['d' + i] || 0;
        chiSquared += (observed - expected) * (observed - expected) / expected;
      }
      // 99 degrees of freedom: mean 99, standard deviation about 14.
      // The p-value of 160 is below 1e-4.
      assertTrue(chiSquared < 160, `chi-squared ${chiSquared}, counts ${JSON.stringify(counts)}`);
    },

    // With `count` equal to the collection size, every request returns all
    // keys. Only a random order makes the first key uniform over them: the
    // shuffle of a reservoir sample, or the rank order of a bottomK sample.
    testFirstEntryIsUniformOverDocuments: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'd', n);

      const counts = {};
      for (let seed = 1; seed <= numSeeds; ++seed) {
        const first = sampleOk(cn, { method, count: n, seed: String(seed) }).result[0];
        counts[first] = (counts[first] || 0) + 1;
      }
      const expected = numSeeds / n;
      let chiSquared = 0;
      for (let i = 0; i < n; ++i) {
        const observed = counts['d' + i] || 0;
        chiSquared += (observed - expected) * (observed - expected) / expected;
      }
      // 99 degrees of freedom, as above.
      assertTrue(chiSquared < 160, `chi-squared ${chiSquared}, counts ${JSON.stringify(counts)}`);
    },

    testNoBiasFromDocumentIdGaps: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'a', n / 2);
      // Document ids come from the hybrid logical clock. The pause puts a
      // large gap between the ids of the two halves. A sampler that seeks
      // to random id values picks the documents after the gap far more often.
      internal.sleep(2);
      insertKeyed(cn, 'b', n / 2);

      const counts = pickCounts();
      let picksA = 0;
      for (let i = 0; i < n / 2; ++i) {
        picksA += counts['a' + i] || 0;
      }
      // Expected 5000 of 10000 picks, standard deviation about 48.
      assertTrue(Math.abs(picksA - 5000) < 300, `picks from first half: ${picksA}`);
    },
  };
}

function CollectionSampleConcurrentWritesSuite() {
  const cn = 'UnitTestsSampleConcurrent';
  const k = 50;
  const numJobs = 20;

  function fetchJob(id) {
    for (let i = 0; i < 600; ++i) {
      const res = arango.PUT_RAW('/_api/job/' + id, '');
      if (res.code !== 204) {
        return res;
      }
      internal.sleep(0.1);
    }
    throw new Error('async sample job ' + id + ' did not finish');
  }

  return {
    setUp: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'd', 2000);
    },

    tearDown: function () {
      db._drop(cn);
    },

    testSamplingWhileWriting: function () {
      const everExisted = new Set();
      for (let i = 0; i < 2000; ++i) {
        everExisted.add('d' + i);
      }

      const jobIds = [];
      for (let round = 0; round < numJobs; ++round) {
        const res = arango.POST_RAW(sampleUrl(cn), { format: 'keys', count: k, seed: String(round) },
                                    { 'x-arango-async': 'store' });
        assertEqual(202, res.code);
        jobIds.push(res.headers['x-arango-async-id']);

        const inserted = [];
        for (let i = 0; i < 100; ++i) {
          inserted.push({ _key: `n${round}_${i}` });
          everExisted.add(`n${round}_${i}`);
        }
        db[cn].insert(inserted);
        const removed = [];
        for (let i = round * 50; i < (round + 1) * 50; ++i) {
          removed.push('d' + i);
        }
        db[cn].remove(removed);
      }

      jobIds.forEach((id) => {
        const res = fetchJob(id);
        assertEqual(200, res.code, JSON.stringify(res.parsedBody));
        const result = res.parsedBody.result;
        assertTrue(result.length <= k);
        assertNoDuplicates(result);
        result.forEach((key) => {
          assertTrue(everExisted.has(key), key);
        });
      });
    },
  };
}

// The pinned keys were computed with an independent implementation of XXH64
// and bottom-k selection. They do not depend on the number of shards.
function CollectionSampleBottomKSuite() {
  const cn = 'UnitTestsSampleBottomK';
  const otherCn = 'UnitTestsSampleBottomKOther';

  return {
    setUp: function () {
      db._drop(cn);
      db._create(cn, collectionOptions);
      insertKeyed(cn, 'd', 1000);
    },

    tearDown: function () {
      db._drop(cn);
      db._drop(otherCn);
    },

    testIsTheDefault: function () {
      assertEqual(sampleOk(cn, { method: 'bottomK', count: 25, seed: '5' }).result,
                  sampleOk(cn, { count: 25, seed: '5' }).result);
    },

    testMatchesPinnedSample: function () {
      assertEqual(['d938', 'd895', 'd359', 'd363', 'd993', 'd513', 'd717', 'd4', 'd98', 'd105'],
                  sampleOk(cn, { count: 10, seed: '12345' }).result);
    },

    testEveryPrefixIsASmallerSample: function () {
      const large = sampleOk(cn, { count: 50, seed: '8' }).result;
      const small = sampleOk(cn, { count: 10, seed: '8' }).result;
      assertEqual(large.slice(0, 10), small);
    },

    testSameSampleForAnyNumberOfShards: function () {
      db._drop(otherCn);
      db._create(otherCn, { numberOfShards: 1 });
      insertKeyed(otherCn, 'd', 1000);
      assertEqual(sampleOk(otherCn, { count: 30, seed: '21' }).result,
                  sampleOk(cn, { count: 30, seed: '21' }).result);
    },

    // Every inserted key can push at most one key out of the sample.
    testInsertsChangeFewEntries: function () {
      const before = sampleOk(cn, { count: 50, seed: '13' }).result;
      insertKeyed(cn, 'n', 10);
      const after = new Set(sampleOk(cn, { count: 50, seed: '13' }).result);
      const kept = before.filter((key) => after.has(key)).length;
      assertTrue(kept >= 40, `kept ${kept} of 50`);
    },
  };
}

function forMethod(suite, method, suffix) {
  const derived = {};
  deriveTestSuite(suite(method), derived, suffix);
  return derived;
}

function CollectionSampleResultsBottomKSuite() {
  return forMethod(CollectionSampleResultsSuite, 'bottomK', '_BottomK');
}

function CollectionSampleResultsReservoirSuite() {
  return forMethod(CollectionSampleResultsSuite, 'reservoir', '_Reservoir');
}

function CollectionSampleDistributionBottomKSuite() {
  return forMethod(CollectionSampleDistributionSuite, 'bottomK', '_BottomK');
}

function CollectionSampleDistributionReservoirSuite() {
  return forMethod(CollectionSampleDistributionSuite, 'reservoir', '_Reservoir');
}

function CollectionSampleStreamingTransactionSuite() {
  const cn = 'UnitTestsSampleTrx';
  const other = 'UnitTestsSampleTrxOther';
  let trx = null;

  function trxHeader() {
    return { 'x-arango-trx-id': trx._id };
  }

  return {
    setUp: function () {
      db._drop(cn);
      db._drop(other);
      db._create(cn, collectionOptions);
      db._create(other, collectionOptions);
    },

    tearDown: function () {
      if (trx !== null) {
        trx.abort();
        trx = null;
      }
      db._drop(cn);
      db._drop(other);
    },

    testSeesUncommittedInserts: function () {
      trx = db._createTransaction({ collections: { write: [cn] } });
      const docs = [];
      for (let i = 0; i < 20; ++i) {
        docs.push({ _key: 't' + i });
      }
      trx.collection(cn).insert(docs);

      const inside = sampleOk(cn, { count: 100 }, trxHeader());
      assertEqual(20, inside.count);
      assertEqual(docs.map((d) => d._key).sort(), inside.result.sort());

      assertEqual(0, sampleOk(cn, { count: 100 }).count);
    },

    testDoesNotSeeUncommittedRemovals: function () {
      insertKeyed(cn, 'd', 10);
      trx = db._createTransaction({ collections: { write: [cn] } });
      trx.collection(cn).remove('d0');

      const inside = sampleOk(cn, { count: 100 }, trxHeader());
      assertEqual(9, inside.count);
      assertFalse(inside.result.includes('d0'));

      assertEqual(10, sampleOk(cn, { count: 100 }).count);
    },

    testImplicitCollection: function () {
      insertKeyed(cn, 'd', 10);
      trx = db._createTransaction({ collections: { read: [other] } });
      assertEqual(10, sampleOk(cn, { count: 100 }, trxHeader()).count);
    },

    testUndeclaredCollectionWithoutImplicit: function () {
      insertKeyed(cn, 'd', 10);
      trx = db._createTransaction({
        collections: { read: [other] },
        allowImplicit: false,
      });
      const res = sample(cn, { format: 'keys', count: 100 }, trxHeader());
      assertTrue(res.parsedBody.error, JSON.stringify(res.parsedBody));
      assertEqual(errors.ERROR_TRANSACTION_UNREGISTERED_COLLECTION.code,
                  res.parsedBody.errorNum, JSON.stringify(res.parsedBody));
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
  jsunity.run(CollectionSampleValidationSuite);
  jsunity.run(CollectionSampleResultsBottomKSuite);
  jsunity.run(CollectionSampleResultsReservoirSuite);
  jsunity.run(CollectionSampleReproducibilitySuite);
  jsunity.run(CollectionSampleBottomKSuite);
  jsunity.run(CollectionSampleDistributionBottomKSuite);
  jsunity.run(CollectionSampleDistributionReservoirSuite);
  jsunity.run(CollectionSampleConcurrentWritesSuite);
  jsunity.run(CollectionSampleStreamingTransactionSuite);
} finally {
  db._useDatabase('_system');
  db._dropDatabase(testDb);
}

return jsunity.done();
