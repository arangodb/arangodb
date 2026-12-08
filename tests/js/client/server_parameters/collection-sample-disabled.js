/*jshint globalstrict:false, strict:false */
/* global getOptions, arango, assertEqual, assertTrue */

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

if (getOptions === true) {
  return {
    'collection-sample.enabled': 'false',
  };
}

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const errors = arangodb.errors;
const internal = require('internal');
const { instanceRole } = require('@arangodb/testutils/instance');
const IM = global.instanceManager;

// Sends a shard request to the leader of a shard, as a Coordinator does.
function sampleShardOnDBServer(collection, body) {
  const shards = collection.shards(true);
  const shard = Object.keys(shards)[0];
  const size = collection.count(true)[shard];
  const url = `/_db/${encodeURIComponent(db._name())}/_api/collection/${shard}/sample`;
  const leader = IM.arangods.find((server) => server.matches(instanceRole.dbServer, shards[shard][0]));
  const res = leader.toThisInstance(() => arango.POST_RAW(url, body));
  return { code: res.code, body: res.parsedBody, size };
}

function CollectionSampleDisabledSuite() {
  const cn = 'UnitTestsSampleDisabled';
  const testDb = 'UnitTestsSampleDisabledDatabase';

  const assertForbidden = function (res) {
    assertEqual(403, res.code, JSON.stringify(res.parsedBody));
    assertTrue(res.parsedBody.error);
    assertEqual(errors.ERROR_HTTP_FORBIDDEN.code, res.parsedBody.errorNum);
  };

  return {
    setUpAll: function () {
      db._useDatabase('_system');
      try {
        db._dropDatabase(testDb);
      } catch (err) {}
      db._createDatabase(testDb);
      db._useDatabase(testDb);
      db._create(cn, { numberOfShards: 3 }).insert([{ _key: 'a' }, { _key: 'b' }]);
    },

    tearDownAll: function () {
      db._useDatabase('_system');
      db._dropDatabase(testDb);
    },

    testValidRequestIsForbidden: function () {
      assertForbidden(arango.POST_RAW(`/_api/collection/${cn}/sample`, { format: 'keys', count: 1, seed: '1' }));
    },

    testInvalidRequestIsForbidden: function () {
      assertForbidden(arango.POST_RAW(`/_api/collection/${cn}/sample`, { format: 'documents' }));
    },

    testUnknownCollectionIsForbidden: function () {
      assertForbidden(arango.POST_RAW(`/_api/collection/${cn}Missing/sample`, { format: 'keys', count: 1 }));
    },

    // The Coordinators apply the option, so DB-Servers serve shard requests
    // regardless of it.
    testDBServerIgnoresOption: function () {
      if (!internal.isCluster()) {
        return;
      }
      const res = sampleShardOnDBServer(db._collection(cn), { format: 'keys', count: 1, seed: '1' });
      assertEqual(200, res.code, JSON.stringify(res.body));
      assertEqual(Math.min(1, res.size), res.body.count);
    },
  };
}

jsunity.run(CollectionSampleDisabledSuite);
return jsunity.done();
