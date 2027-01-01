/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global assertTrue */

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
const db = require('@arangodb').db;
const internal = require('internal');
const { instanceRole } = require('@arangodb/testutils/instance');
const IM = global.instanceManager;

const pauseFailurePoint = 'holdReadLockCollection::pause';
const pausedSignal = 'holdReadLockCollection::paused';

function holdReadLockOnDroppedDatabaseSuite() {
  'use strict';
  const dbName = 'UnitTestsHoldReadLockDroppedDb';
  const cn = 'UnitTestsCollection';

  const dbServer = (id) => IM.arangods.find((a) => a.matches(instanceRole.dbServer, id));

  const waitForFailurePoint = (server, name) => {
    for (let i = 0; i < 600; ++i) {
      if (server.debugGetFailurePoints().includes(name)) {
        return;
      }
      internal.sleep(0.1);
    }
    throw new Error(`${server.name} never reached failure point ${name}`);
  };

  return {
    setUp: function () {
      IM.debugClearFailAt('', instanceRole.dbServer);
    },

    tearDown: function () {
      IM.debugClearFailAt('', instanceRole.dbServer);
      db._useDatabase('_system');
      try {
        db._dropDatabase(dbName);
      } catch (err) {
        // already dropped by the test
      }
    },

    // BTS-2602: a follower's shard synchronization asks the leader for a read
    // lock; dropping the database while that request is in flight must not
    // trip a maintainer-mode assertion on the leader.
    testHoldReadLockWhileDatabaseIsDropped: function () {
      db._createDatabase(dbName);
      db._useDatabase(dbName);
      const c = db._create(cn, { numberOfShards: 1, replicationFactor: 1 });
      const shards = c.shards(true);
      const leader = dbServer(shards[Object.keys(shards)[0]][0]);

      IM.debugSetFailAt(pauseFailurePoint, instanceRole.dbServer, leader.id);
      c.properties({ replicationFactor: 2 });
      waitForFailurePoint(leader, pausedSignal);

      db._useDatabase('_system');
      db._dropDatabase(dbName);

      IM.debugClearFailAt(pauseFailurePoint, instanceRole.dbServer, leader.id);
      // give the released request time to run into the former assertion
      internal.sleep(3);
      // not isRunning(): it caches exitStatus, which makes the harness skip
      // the shutdown request for this server
      assertTrue(leader.checkArangoAlive(), `${leader.name} crashed`);
    },
  };
}

jsunity.run(holdReadLockOnDroppedDatabaseSuite);
return jsunity.done();
