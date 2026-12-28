/*jshint globalstrict:false, strict:false */
/* global getOptions, arango, assertEqual, assertTrue, assertFalse */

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

if (getOptions === true) {
  return {
    'collection-sample.max-count': '0',
    'collection-sample.max-memory-usage': '0',
  };
}

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;

function CollectionSampleUnlimitedSuite() {
  const cn = 'UnitTestsSampleUnlimited';
  const url = `/_api/collection/${cn}/sample`;
  const numDocuments = 100;
  const aboveDefaultMaximum = 1000001;

  return {
    setUpAll: function () {
      db._drop(cn);
      const docs = [];
      for (let i = 0; i < numDocuments; ++i) {
        docs.push({ _key: 'd' + i });
      }
      db._create(cn).insert(docs);
    },

    tearDownAll: function () {
      db._drop(cn);
    },

    testCountAboveDefaultMaximum: function () {
      const res = arango.POST_RAW(url, { format: 'keys', count: aboveDefaultMaximum });
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      assertEqual(numDocuments, res.parsedBody.result.length);
    },

    testCountAboveDefaultMaximumInAql: function () {
      const keys = db._query('RETURN COLLECTION_SAMPLE(@@cn, @count)',
                             { '@cn': cn, count: aboveDefaultMaximum }).toArray()[0];
      assertEqual(numDocuments, keys.length);
    },

    // Without limits, a sample that cannot be allocated still fails cleanly.
    testImpossibleCountFailsAndServerStaysUsable: function () {
      // The memory for 2^61 entries does not fit into 64 bits.
      for (const count of [Math.pow(2, 55), Math.pow(2, 61)]) {
        const failed = arango.POST_RAW(url, { format: 'keys', count });
        assertTrue(failed.code >= 500, JSON.stringify(failed));
        assertTrue(failed.parsedBody.error);
        const res = arango.POST_RAW(url, { format: 'keys', count: 10 });
        assertEqual(200, res.code, JSON.stringify(res.parsedBody));
        assertEqual(10, res.parsedBody.result.length);
      }
    },
  };
}

jsunity.run(CollectionSampleUnlimitedSuite);
return jsunity.done();
