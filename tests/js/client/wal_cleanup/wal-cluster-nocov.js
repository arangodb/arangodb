/* jshint globalstrict:true, strict:true, maxlen: 5000 */
/* global print */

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

const jsunity = require("jsunity");
const {assertTrue, assertFalse} = jsunity.jsUnity.assertions;
const arangodb = require('@arangodb');
const db = arangodb.db;
let IM = global.instanceManager;
let { instanceRole } = require('@arangodb/testutils/instance');

const {
  versionHas
} = require('@arangodb/test-helper');

const cn = "UnitTestsWalCleanup";

// getMetric() matches by prefix, which would also sum up
// rocksdb_archived_wal_files_size, so match the exact series name here
let getArchivedWalFiles = function(instance) {
  const re = /^rocksdb_archived_wal_files(\{[^}]*\})?\s+([0-9.]+)\s*$/;
  for (const line of instance.getAllMetric('').split('\n')) {
    const match = line.match(re);
    if (match !== null) {
      return Number(match[2]);
    }
  }
  return NaN;
};

function WalCleanupSuite () {
  'use strict';

  // the second drop proves files archived after the first cleanup get deleted.
  // archived files can get pruned within seconds (on agents there is no
  // replication holding them back), so insertData must be short enough
  // that every growth and every shrinkage is sampled at least once
  let run = function(insertData, getPrunableCount) {
    const steps = ['growth', 'shrinkage', 'growth', 'shrinkage'];
    let step = 0;
    let peak = null;
    const timeout = (versionHas('tsan') || versionHas('arm')) ? 1200 : 600;
    let time = require("internal").time;
    const start = time();
    let count = null;

    while (true) {
      insertData();

      count = getPrunableCount();
      assertFalse(isNaN(count), "archived WAL files metric not found");
      if (peak === null) {
        peak = count;
      } else if (steps[step] === 'growth') {
        // measure growth from the lowest count since the last drop
        if (count > peak) {
          step++;
        }
        peak = count;
      } else if (count > peak) {
        peak = count;
      } else if (count < peak) {
        peak = count;
        step++;
      }

      if (step === steps.length) {
        break;
      }

      assertFalse(time() - start > timeout,
                  `time's up for this test! waiting for ${steps[step]} ` +
                  `(step ${step}), peak: ${peak}, archived WAL files: ${count}`);
    }
  };

  return {
    setUpAll: function() {
      IM.rememberConnection();
    },
    setUp: function() {
      IM.reconnectMe();
    },

    tearDown: function() {
      IM.reconnectMe();
    },

    testAgent: function() {
      const huge = Array(128).join("XYZ");
      let docs = [];
      for (let i = 0; i < 100; ++i) {
        docs.push({ huge });
      }

      let insertData = function() {
        let c = db._collection(cn);
        for (let i = 0; i < 20; ++i) {
          c.insert(docs);
        }
        require("internal").wal.flush(true, true);
      };

      const agents = IM.getInstancesRole(instanceRole.agent);
      assertTrue(agents.length > 0, "no agents found");
      const agent = agents[0];
      print("connecting to ", agent.name);
      agent.toThisInstance(() => {
        try {
          db._drop(cn);
          db._create(cn);
          run(insertData, () => getArchivedWalFiles(agent));
        } finally {
          db._drop(cn);
        }
      });
    },

    testDBServer: function() {
      const huge = Array(128).join("XYZ");
      let docs = [];
      for (let i = 0; i < 100; ++i) {
        docs.push({ huge });
      }

      const coordinators = IM.getInstancesRole(instanceRole.coordinator);
      assertTrue(coordinators.length > 0, "no coordinators found");
      const coordinator = coordinators[0];

      const dbservers = IM.getInstancesRole(instanceRole.dbserver);
      assertTrue(dbservers.length > 0, "no dbservers found");
      const dbserver = dbservers[0];

      require("console").warn("connecting to dbserver", dbserver.name);

      let insertData = function() {
        coordinator.toThisInstance(() => {
          let c = db._collection(cn);
          for (let i = 0; i < 25; ++i) {
            c.insert(docs);
          }
        });
      };

      try {
        coordinator.toThisInstance(() => {
          db._drop(cn);
          db._create(cn, { numberOfShards: dbservers.length });
          run(insertData, () => getArchivedWalFiles(dbserver));
        });
      } finally {
        IM.reconnectMe();
        db._drop(cn);
      }
    },

  };
}

jsunity.run(WalCleanupSuite);

return jsunity.done();
