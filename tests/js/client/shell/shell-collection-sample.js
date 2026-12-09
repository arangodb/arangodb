/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global assertTrue, assertEqual, assertNotEqual, fail */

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

const testDb = 'UnitTestsShellSampleDatabase';
const cn = 'UnitTestsShellSample';
const n = 100;

function assertBadParameter(callback) {
  try {
    callback();
    fail();
  } catch (err) {
    assertEqual(errors.ERROR_BAD_PARAMETER.code, err.errorNum, String(err));
  }
}

function CollectionSampleShellSuite() {
  let collection;

  return {
    setUpAll: function () {
      collection = db._create(cn, { numberOfShards: 3 });
      const docs = [];
      for (let i = 0; i < n; ++i) {
        docs.push({ _key: 'k' + i });
      }
      collection.insert(docs);
    },

    tearDownAll: function () {
      db._drop(cn);
    },

    testCountReturnsArrayOfKeys: function () {
      const keys = collection.sample(10);
      assertTrue(Array.isArray(keys));
      assertEqual(10, keys.length);
      assertEqual(10, new Set(keys).size);
      keys.forEach((key) => assertTrue(collection.exists(key) !== false, key));
    },

    testCountAboveSizeReturnsAllKeys: function () {
      assertEqual(n, collection.sample({ count: 1000 }).length);
    },

    testSameSeedSameKeys: function () {
      assertEqual(collection.sample({ count: 20, seed: '42' }),
                  collection.sample({ count: 20, seed: '42' }));
    },

    testSafeIntegerSeedEqualsStringSeed: function () {
      assertEqual(collection.sample({ count: 20, seed: '42' }),
                  collection.sample({ count: 20, seed: 42 }));
    },

    testReservoirShuffleOnlyChangesOrder: function () {
      const shuffled = collection.sample({ count: 20, seed: '7', method: 'reservoir' });
      const unshuffled = collection.sample({ count: 20, seed: '7', method: 'reservoir', shuffle: false });
      assertEqual(shuffled.slice().sort(), unshuffled.slice().sort());
      assertNotEqual(shuffled, unshuffled);
    },

    testInvalidArgumentsThrow: function () {
      assertBadParameter(() => collection.sample(-1));
      assertBadParameter(() => collection.sample({}));
      assertBadParameter(() => collection.sample({ count: 1, seed: 2 ** 60 }));
      assertBadParameter(() => collection.sample({ count: 1, limit: 1 }));
      assertBadParameter(() => collection.sample({ count: 1, format: 'documents' }));
      assertBadParameter(() => collection.sample({ count: 1, method: 'random' }));
      assertBadParameter(() => collection.sample({ count: 1, shuffle: false }));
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
  jsunity.run(CollectionSampleShellSuite);
} finally {
  db._useDatabase('_system');
  db._dropDatabase(testDb);
}

return jsunity.done();
