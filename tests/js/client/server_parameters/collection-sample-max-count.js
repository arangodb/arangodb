/*jshint globalstrict:false, strict:false */
/* global getOptions, arango, assertEqual, assertTrue, assertFalse */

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

const maxCount = 10;

if (getOptions === true) {
  return {
    'collection-sample.max-count': String(maxCount),
  };
}

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const errors = arangodb.errors;

function CollectionSampleMaxCountSuite() {
  const cn = 'UnitTestsSampleMaxCount';
  const testDb = 'UnitTestsSampleMaxCountDatabase';
  const url = `/_api/collection/${cn}/sample`;

  return {
    setUpAll: function () {
      db._useDatabase('_system');
      try {
        db._dropDatabase(testDb);
      } catch (err) {}
      db._createDatabase(testDb);
      db._useDatabase(testDb);
      const c = db._create(cn, { numberOfShards: 3 });
      const docs = [];
      for (let i = 0; i < 100; ++i) {
        docs.push({ _key: 'd' + i });
      }
      c.insert(docs);
    },

    tearDownAll: function () {
      db._useDatabase('_system');
      db._dropDatabase(testDb);
    },

    testCountAtMaximum: function () {
      const res = arango.POST_RAW(url, { format: 'keys', count: maxCount, seed: '1' });
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      assertFalse(res.parsedBody.error);
      assertEqual(maxCount, res.parsedBody.result.length);
    },

    testCountAboveMaximum: function () {
      const res = arango.POST_RAW(url, { format: 'keys', count: maxCount + 1, seed: '1' });
      assertEqual(400, res.code, JSON.stringify(res.parsedBody));
      assertTrue(res.parsedBody.error);
      assertEqual(errors.ERROR_BAD_PARAMETER.code, res.parsedBody.errorNum);
    },

    testMaximumAppliesEvenIfCollectionIsSmaller: function () {
      const small = cn + 'Small';
      db._drop(small);
      db._create(small).insert([{ _key: 'a' }]);
      try {
        const res = arango.POST_RAW(`/_api/collection/${small}/sample`, { format: 'keys', count: maxCount + 1 });
        assertEqual(400, res.code, JSON.stringify(res.parsedBody));
      } finally {
        db._drop(small);
      }
    },
  };
}

jsunity.run(CollectionSampleMaxCountSuite);
return jsunity.done();
