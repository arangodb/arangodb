/*jshint globalstrict:false, strict:false */
/* global arango, assertEqual */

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

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const { getMetric, getCompleteMetricsValues } = require('@arangodb/test-helper');

function CollectionSampleMetricsSuite() {
  const cn = 'UnitTestsSampleMetrics';
  const testDb = 'UnitTestsSampleMetricsDatabase';
  const documents = 100;

  // Coordinators and single servers record every request they answer. The
  // scanned entries are recorded where the primary index is read: on DB
  // servers in a cluster, otherwise on the single server.
  // The metrics API is only available in the _system database.
  const readMetrics = function () {
    const endpoint = arango.getEndpoint();
    db._useDatabase('_system');
    try {
      return {
        requests: getMetric(endpoint, 'arangodb_collection_sample_requested_count_count'),
        requestedCount: getMetric(endpoint, 'arangodb_collection_sample_requested_count_sum'),
        durations: getMetric(endpoint, 'arangodb_collection_sample_duration_count'),
        scannedEntries: getCompleteMetricsValues('arangodb_collection_sample_scanned_entries_total'),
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
      const docs = [];
      for (let i = 0; i < documents; ++i) {
        docs.push({ _key: 'd' + i });
      }
      db._create(cn, { numberOfShards: 3 }).insert(docs);
    },

    tearDownAll: function () {
      db._useDatabase('_system');
      db._dropDatabase(testDb);
    },

    testSuccessfulRequestIsRecorded: function () {
      const before = readMetrics();
      // With count equal to the number of documents, every shard gets a share
      // and reads its whole primary index, so the scanned entries add up to
      // the number of documents.
      const res = arango.POST_RAW(`/_api/collection/${cn}/sample`, { format: 'keys', count: documents, seed: '1' });
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      const after = readMetrics();

      assertEqual(1, after.requests - before.requests);
      assertEqual(documents, after.requestedCount - before.requestedCount);
      assertEqual(1, after.durations - before.durations);
      assertEqual(documents, after.scannedEntries - before.scannedEntries);
    },

    testRejectedRequestIsNotRecorded: function () {
      const before = readMetrics();
      const res = arango.POST_RAW(`/_api/collection/${cn}/sample`, { format: 'keys', count: -1 });
      assertEqual(400, res.code, JSON.stringify(res.parsedBody));
      const after = readMetrics();

      assertEqual(before, after);
    },
  };
}

jsunity.run(CollectionSampleMetricsSuite);
return jsunity.done();
