/*jshint globalstrict:false, strict:false */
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

const jsunity = require('jsunity');
const arangodb = require('@arangodb');
const db = arangodb.db;
const internal = require('internal');
const CI = require('@arangodb/cluster-info');
const IM = global.instanceManager;

function CollectionSampleFailoverSuite() {
  'use strict';
  const testDb = 'UnitTestsSampleFailoverDatabase';
  const cn = 'UnitTestsSampleFailover';
  let stoppedServer = null;

  function shardLeaders() {
    CI.flush();
    const info = CI.getCollectionInfo(testDb, cn);
    const leaders = {};
    Object.keys(info.shards).forEach((shard) => {
      leaders[shard] = info.shards[shard][0];
    });
    return leaders;
  }

  function waitForInSyncFollowers() {
    for (let i = 0; i < 300; ++i) {
      CI.flush();
      const info = CI.getCollectionInfo(testDb, cn);
      const inSync = Object.keys(info.shards).every((shard) => {
        const current = CI.getCollectionInfoCurrent(testDb, cn, shard);
        return current.servers.length === 2 && current.failoverCandidates.length === 2;
      });
      if (inSync) {
        // Wait until the followers have also processed the end of their
        // SynchronizeShard job, so that the failover below can happen.
        internal.wait(1);
        return;
      }
      internal.wait(0.5);
    }
    throw new Error('followers of ' + cn + ' did not get in sync');
  }

  function waitForNewLeaders(oldLeader, affectedShards) {
    for (let i = 0; i < 600; ++i) {
      const leaders = shardLeaders();
      if (affectedShards.every((shard) => leaders[shard] !== oldLeader &&
                                          !leaders[shard].startsWith('_'))) {
        return;
      }
      internal.wait(0.5);
    }
    throw new Error('no failover for shards ' + JSON.stringify(affectedShards));
  }

  function sample(seed) {
    const res = arango.POST_RAW(`/_api/collection/${cn}/sample`, { format: 'keys', count: 100, seed });
    assertEqual(200, res.code, JSON.stringify(res.parsedBody));
    assertFalse(res.parsedBody.error);
    return res.parsedBody.result;
  }

  return {
    setUp: function () {
      db._useDatabase('_system');
      try {
        db._dropDatabase(testDb);
      } catch (err) {}
      db._createDatabase(testDb);
      db._useDatabase(testDb);
      const c = db._create(cn, { numberOfShards: 3, replicationFactor: 2 });
      const docs = [];
      for (let i = 0; i < 2000; ++i) {
        docs.push({ _key: 'd' + i, value: i });
      }
      c.insert(docs);
      waitForInSyncFollowers();
    },

    tearDown: function () {
      if (stoppedServer !== null) {
        IM.continueServerWaitOk(stoppedServer);
        stoppedServer = null;
      }
      db._useDatabase('_system');
      db._dropDatabase(testDb);
    },

    testSameResultAfterLeaderFailover: function () {
      const before = sample('4711');

      const leaders = shardLeaders();
      const oldLeader = leaders[Object.keys(leaders)[0]];
      const affectedShards = Object.keys(leaders).filter((shard) => leaders[shard] === oldLeader);
      IM.stopServerWaitFailed(oldLeader);
      stoppedServer = oldLeader;
      waitForNewLeaders(oldLeader, affectedShards);

      const after = sample('4711');
      assertEqual(before, after);
    },
  };
}

jsunity.run(CollectionSampleFailoverSuite);
return jsunity.done();
