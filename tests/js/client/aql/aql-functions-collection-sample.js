/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global arango, assertTrue, assertFalse, assertEqual, assertNotEqual */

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
const errors = arangodb.errors;
const { assertQueryError } = require('@arangodb/aql-helper');

const cn = 'UnitTestsAqlCollectionSample';
const other = 'UnitTestsAqlCollectionSampleOther';
const n = 1000;

const sampleKeys = function (count, seed) {
  const bindVars = { '@cn': cn, count };
  let query = 'RETURN COLLECTION_SAMPLE(@@cn, @count)';
  if (seed !== undefined) {
    bindVars.seed = seed;
    query = 'RETURN COLLECTION_SAMPLE(@@cn, @count, @seed)';
  }
  return db._query(query, bindVars).toArray()[0];
};

const sampleKeysViaRest = function (count, seed) {
  return arango.POST(`/_api/collection/${cn}/sample`,
                     { format: 'keys', count, seed }).result;
};

function AqlCollectionSampleSuite() {
  return {
    setUpAll: function () {
      db._drop(cn);
      db._drop(other);
      const c = db._create(cn, { numberOfShards: 3 });
      db._create(other, { numberOfShards: 3 });
      const docs = [];
      for (let i = 0; i < n; ++i) {
        docs.push({ _key: 'd' + i, value: i });
      }
      c.insert(docs);
    },

    tearDownAll: function () {
      db._drop(cn);
      db._drop(other);
    },

    tearDown: function () {
      db[other].truncate({ compact: false });
    },

    testReturnsDistinctExistingKeys: function () {
      const keys = sampleKeys(10, '1');
      assertEqual(10, keys.length);
      assertEqual(10, new Set(keys).size);
      keys.forEach((key) => assertTrue(db[cn].exists(key), key));
    },

    testCountAboveCollectionSizeReturnsAllKeys: function () {
      const keys = sampleKeys(n + 10, '1');
      assertEqual(n, keys.length);
      assertEqual(n, new Set(keys).size);
    },

    testZeroCountReturnsNoKeys: function () {
      assertEqual([], sampleKeys(0, '1'));
    },

    testSameSeedReturnsSameKeys: function () {
      assertEqual(sampleKeys(20, '4711'), sampleKeys(20, '4711'));
    },

    testOtherSeedReturnsOtherKeys: function () {
      assertNotEqual(sampleKeys(20, '4711'), sampleKeys(20, '4712'));
    },

    testCountAsIntegralDouble: function () {
      const keys = db._query('RETURN COLLECTION_SAMPLE(@@cn, FLOOR(21 / 2), "4711")',
                             { '@cn': cn }).toArray()[0];
      assertEqual(sampleKeys(10, '4711'), keys);
    },

    testFullRangeSeedString: function () {
      assertEqual(sampleKeys(20, '18446744073709551615'),
                  sampleKeysViaRest(20, '18446744073709551615'));
    },

    testNullSeedDrawsSeed: function () {
      assertEqual(10, sampleKeys(10, null).length);
    },

    testMatchesRestApi: function () {
      assertEqual(sampleKeysViaRest(25, '42'), sampleKeys(25, '42'));
    },

    testCollectionAsStringBindParameter: function () {
      const keys = db._query('RETURN COLLECTION_SAMPLE(@cn, 5, "42")', { cn }).toArray()[0];
      assertEqual(sampleKeys(5, '42'), keys);
    },

    testCollectionAsName: function () {
      const keys = db._query(`RETURN COLLECTION_SAMPLE(${cn}, 5, "42")`).toArray()[0];
      assertEqual(sampleKeys(5, '42'), keys);
    },

    testJoinWithCollection: function () {
      const expected = sampleKeys(10, '42').sort();
      const docs = db._query(`
        LET keys = COLLECTION_SAMPLE(@@cn, 10, "42")
        FOR d IN @@cn FILTER d._key IN keys SORT d._key RETURN d`, { '@cn': cn }).toArray();
      assertEqual(expected, docs.map((d) => d._key));
      docs.forEach((d) => assertEqual('d' + d.value, d._key));
    },

    testUnknownCollection: function () {
      assertQueryError(errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND.code,
                       'RETURN COLLECTION_SAMPLE("UnitTestsDoesNotExist", 1)');
      assertQueryError(errors.ERROR_ARANGO_DATA_SOURCE_NOT_FOUND.code,
                       'RETURN COLLECTION_SAMPLE(@@cn, 1)', { '@cn': 'UnitTestsDoesNotExist' });
    },

    testWrongNumberOfArguments: function () {
      assertQueryError(errors.ERROR_QUERY_FUNCTION_ARGUMENT_NUMBER_MISMATCH.code,
                       'RETURN COLLECTION_SAMPLE(@@cn)', { '@cn': cn });
      assertQueryError(errors.ERROR_QUERY_FUNCTION_ARGUMENT_NUMBER_MISMATCH.code,
                       'RETURN COLLECTION_SAMPLE(@@cn, 1, "1", 1)', { '@cn': cn });
    },

    testInvalidCollectionOrCount: function () {
      const typeMismatch = errors.ERROR_QUERY_FUNCTION_ARGUMENT_TYPE_MISMATCH.code;
      assertQueryError(typeMismatch, 'RETURN COLLECTION_SAMPLE(42, 1)');
      assertQueryError(typeMismatch, 'RETURN COLLECTION_SAMPLE(@@cn, "10")', { '@cn': cn });
      assertQueryError(typeMismatch, 'RETURN COLLECTION_SAMPLE(@@cn, null)', { '@cn': cn });
      assertQueryError(typeMismatch, 'RETURN COLLECTION_SAMPLE(@@cn, -1)', { '@cn': cn });
      assertQueryError(typeMismatch, 'RETURN COLLECTION_SAMPLE(@@cn, 1.5)', { '@cn': cn });
    },

    testCountAboveMaxCount: function () {
      // The default of --collection-sample.max-count is 1000000.
      assertQueryError(errors.ERROR_BAD_PARAMETER.code,
                       'RETURN COLLECTION_SAMPLE(@@cn, 1000001)', { '@cn': cn });
    },

    // As in the REST API, the seed is a decimal string, because AQL numbers
    // cannot hold every unsigned 64-bit integer.
    testSeedThatIsNoDecimalString: function () {
      const badParameter = errors.ERROR_BAD_PARAMETER.code;
      assertQueryError(badParameter, 'RETURN COLLECTION_SAMPLE(@@cn, 1, 4711)', { '@cn': cn });
      assertQueryError(badParameter, 'RETURN COLLECTION_SAMPLE(@@cn, 1, "abc")', { '@cn': cn });
      assertQueryError(badParameter, 'RETURN COLLECTION_SAMPLE(@@cn, 1, "-1")', { '@cn': cn });
      assertQueryError(badParameter, 'RETURN COLLECTION_SAMPLE(@@cn, 1, true)', { '@cn': cn });
    },

    testAccessAfterModificationIsRejected: function () {
      const afterModification = errors.ERROR_QUERY_ACCESS_AFTER_MODIFICATION.code;
      assertQueryError(afterModification,
                       'INSERT {} INTO @@cn RETURN COLLECTION_SAMPLE(@@cn, 1)', { '@cn': cn });
      // Any modification counts, also one of another collection.
      assertQueryError(afterModification,
                       'INSERT {} INTO @@other RETURN COLLECTION_SAMPLE(@@cn, 1)',
                       { '@cn': cn, '@other': other });
      assertEqual(n, db[cn].count());
      assertEqual(0, db[other].count());
    },

    testAccessBeforeModificationIsAllowed: function () {
      const keys = sampleKeys(5, '42');
      db._query(`
        LET keys = COLLECTION_SAMPLE(@@cn, 5, "42")
        FOR k IN keys INSERT { _key: k } INTO @@other`, { '@cn': cn, '@other': other });
      assertEqual(keys.sort(), db[other].toArray().map((d) => d._key).sort());
    },

    testSeesOwnWritesInStreamingTransaction: function () {
      const trx = db._createTransaction({ collections: { write: [cn] } });
      try {
        trx.collection(cn).insert({ _key: 'added' });
        const keys = trx.query('RETURN COLLECTION_SAMPLE(@@cn, @count, "1")',
                               { '@cn': cn, count: n + 1 }).toArray()[0];
        assertEqual(n + 1, keys.length);
        assertTrue(keys.includes('added'));
      } finally {
        trx.abort();
      }
      assertFalse(db[cn].exists('added'));
    },
  };
}

jsunity.run(AqlCollectionSampleSuite);
return jsunity.done();
