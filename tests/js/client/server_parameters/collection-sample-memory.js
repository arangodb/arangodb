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

const maxMemoryUsage = 1024 * 1024;

if (getOptions === true) {
  return {
    'collection-sample.max-memory-usage': String(maxMemoryUsage),
  };
}

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const errors = arangodb.errors;
const { getMetric, getCompleteMetricsValues } = require('@arangodb/test-helper');

function CollectionSampleMemorySuite() {
  const cn = 'UnitTestsSampleMemory';
  const testDb = 'UnitTestsSampleMemoryDatabase';
  const url = `/_api/collection/${cn}/sample`;
  const documents = 100000;

  // The metrics API is only available in the _system database. The sum
  // covers the single server or all DB servers, the endpoint value is the
  // server that this shell is connected to.
  const readMetric = function (name) {
    db._useDatabase('_system');
    try {
      return {
        servers: getCompleteMetricsValues(name),
        endpoint: getMetric(arango.getEndpoint(), name),
      };
    } finally {
      db._useDatabase(testDb);
    }
  };

  return {
    setUpAll: function () {
      db._useDatabase('_system');
      try {
        db._dropDatabase(testDb);
      } catch (err) {}
      db._createDatabase(testDb);
      db._useDatabase(testDb);
      const c = db._create(cn, { numberOfShards: 3 });
      for (let i = 0; i < documents; i += 10000) {
        const docs = [];
        for (let j = i; j < i + 10000; ++j) {
          docs.push({ _key: 'd' + j });
        }
        c.insert(docs);
      }
    },

    tearDownAll: function () {
      db._useDatabase('_system');
      db._dropDatabase(testDb);
    },

    testSmallSampleFitsIntoBudget: function () {
      const res = arango.POST_RAW(url, { format: 'keys', count: 100, seed: '1' });
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      assertEqual(100, res.parsedBody.result.length);
    },

    testLargeSampleExceedsBudget: function () {
      const before = readMetric('arangodb_collection_sample_memory_limit_reached_total');
      const res = arango.POST_RAW(url, { format: 'keys', count: documents, seed: '1' });
      assertEqual(503, res.code, JSON.stringify(res.parsedBody));
      assertTrue(res.parsedBody.error);
      assertEqual(errors.ERROR_RESOURCE_LIMIT.code, res.parsedBody.errorNum);
      assertTrue(res.parsedBody.errorMessage.includes('not enough memory for collection samples'),
                 res.parsedBody.errorMessage);
      const after = readMetric('arangodb_collection_sample_memory_limit_reached_total');
      assertTrue(after.servers > before.servers, { before, after });
    },

    testMemoryIsReleasedAfterRequests: function () {
      arango.POST_RAW(url, { format: 'keys', count: 100, seed: '2' });
      arango.POST_RAW(url, { format: 'keys', count: documents, seed: '2' });
      const usage = readMetric('arangodb_collection_sample_memory_usage');
      assertEqual(0, usage.servers);
      assertEqual(0, usage.endpoint);
    },

    testServerStaysUsableAfterRejection: function () {
      const rejected = arango.POST_RAW(url, { format: 'keys', count: documents, seed: '3' });
      assertEqual(503, rejected.code, JSON.stringify(rejected.parsedBody));
      const res = arango.POST_RAW(url, { format: 'keys', count: 100, seed: '3' });
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      assertFalse(res.parsedBody.error);
    },
  };
}

jsunity.run(CollectionSampleMemorySuite);
return jsunity.done();
