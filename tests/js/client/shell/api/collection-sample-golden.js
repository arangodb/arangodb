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
const crypto = require('@arangodb/crypto');
const db = arangodb.db;
const testDb = 'UnitTestsSampleGoldenDatabase';

// Users rely on a seed returning the same keys in every release. If this hash
// changes, released samples are no longer reproducible: do not update it to
// make the test pass.
const expectedHash = 'e038ab7338cfc77a5d1661085da32245a2af69cd8e5ddd92ea3ec9f43a0dd689';

const numDocuments = 1000000;
const numSeeds = 1000;
const counts = [1, 10, 100, 1000];

// Spreads the seeds over the full 64-bit range, so that seeds above 2^53 are
// covered too.
function seedAt(index) {
  const golden = 0x9e3779b97f4a7c15n;
  return String((BigInt(index + 1) * golden) & 0xffffffffffffffffn);
}

function insertDocuments(cn) {
  const batchSize = 10000;
  for (let first = 0; first < numDocuments; first += batchSize) {
    const docs = [];
    for (let i = first; i < first + batchSize; ++i) {
      docs.push({ _key: 'k' + i });
    }
    db[cn].insert(docs, { silent: true });
  }
}

function sampleKeys(cn, count, seed) {
  const res = arango.POST_RAW(`/_api/collection/${cn}/sample`, { format: 'keys', count, seed });
  assertEqual(200, res.code, JSON.stringify(res.parsedBody));
  assertFalse(res.parsedBody.error);
  return res.parsedBody.result;
}

function CollectionSampleGoldenSuite() {
  const cn = 'UnitTestsSampleGolden';

  return {
    setUpAll: function () {
      db._useDatabase('_system');
      try {
        db._dropDatabase(testDb);
      } catch (err) {}
      db._createDatabase(testDb);
      db._useDatabase(testDb);
      // A bottomK sample depends only on the seed and the keys, so the hash
      // is the same on a single server and for any number of shards.
      db._create(cn, { numberOfShards: 3 });
      insertDocuments(cn);
      assertEqual(numDocuments, db[cn].count());
    },

    tearDownAll: function () {
      db._useDatabase('_system');
      db._dropDatabase(testDb);
    },

    testSamplesMatchGoldenHash: function () {
      const results = [];
      for (let i = 0; i < numSeeds; ++i) {
        const count = counts[i % counts.length];
        const keys = sampleKeys(cn, count, seedAt(i));
        assertEqual(count, keys.length);
        assertEqual(count, new Set(keys).size);
        results.push(keys);
      }
      assertEqual(expectedHash, crypto.sha256(JSON.stringify(results)));
    },
  };
}

jsunity.run(CollectionSampleGoldenSuite);

return jsunity.done();
