/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global arango, assertTrue, assertFalse, assertEqual, assertMatch */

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
const internal = require('internal');
const IM = global.instanceManager;

const testDb = 'UnitTestsSampleFailuresDatabase';
const cn = 'UnitTestsSampleFailures';

function sample() {
  return arango.POST_RAW(
    `/_db/${encodeURIComponent(testDb)}/_api/collection/${cn}/sample`,
    { format: 'keys', count: 10, seed: '42' });
}

// The failure points put a shard name, a server id and a file path into the
// internal message. None of them may reach the client.
function assertSanitizedError(res, expectedMessage) {
  const body = res.parsedBody;
  assertTrue(body.error, JSON.stringify(body));
  assertEqual(500, res.code, JSON.stringify(body));
  assertMatch(expectedMessage, body.errorMessage);
  assertFalse(/PRMR|\.sst|\/tmp|s1 /.test(body.errorMessage), body.errorMessage);
  assertFalse(/caught exception/.test(body.errorMessage), body.errorMessage);
}

function CollectionSampleFailuresSuite() {
  return {
    setUpAll: function () {
      db._create(cn, { numberOfShards: 3 });
      const docs = [];
      for (let i = 0; i < 100; ++i) {
        docs.push({ _key: 'k' + i });
      }
      db[cn].insert(docs);
    },

    tearDownAll: function () {
      db._drop(cn);
    },

    tearDown: function () {
      IM.debugClearFailAt();
    },

    testScanFailure: function () {
      IM.debugSetFailAtNonAgency('CollectionSample::scanFails');
      const expected = internal.isCluster()
        ? /^a DB-Server could not sample its documents: /
        : /^could not sample the collection: /;
      assertSanitizedError(sample(), expected);
    },

    testCountFailure: function () {
      if (!internal.isCluster()) {
        return;
      }
      IM.debugSetFailAtNonAgency('CollectionSample::countFails');
      const res = sample();
      assertEqual(errors.ERROR_CLUSTER_BACKEND_UNAVAILABLE.code, res.parsedBody.errorNum, JSON.stringify(res.parsedBody));
      assertTrue(res.parsedBody.error);
      assertMatch(/^could not count the documents of the collection: /, res.parsedBody.errorMessage);
      assertFalse(/PRMR|s1 /.test(res.parsedBody.errorMessage), res.parsedBody.errorMessage);
    },

    testRecoversAfterFailure: function () {
      IM.debugSetFailAtNonAgency('CollectionSample::scanFails');
      assertTrue(sample().parsedBody.error);
      IM.debugClearFailAt();
      const res = sample();
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      assertEqual(10, res.parsedBody.count);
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
  jsunity.run(CollectionSampleFailuresSuite);
} finally {
  db._useDatabase('_system');
  db._dropDatabase(testDb);
}

return jsunity.done();
