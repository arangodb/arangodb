/*jshint globalstrict:false, strict:false */
/* global arango, assertEqual, assertTrue, assertMatch */

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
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

// Configuration changes stored in the agency must be logged on the coordinator
// with both the old and the new value.
function SecurityLogClusterConfigurationChangesSuite() {
  'use strict';

  const findLogMessage = (search) => {
    const res = arango.GET('/_admin/log/entries?upto=info&search=' +
                           encodeURIComponent(search));
    assertEqual(1, res.messages.length, JSON.stringify(res));
    return res.messages[0].message;
  };

  const numberOfCoordinators = () => {
    const health = arango.GET('/_admin/cluster/health').Health;
    return Object.values(health).filter((s) => s.Role === 'Coordinator').length;
  };

  return {
    setUp: function () {
      arango.DELETE('/_admin/log/entries');
    },

    tearDown: function () {
      arango.PUT('/_admin/cluster/maintenance', '"off"');
    },

    testSupervisionMaintenance: function () {
      arango.PUT('/_admin/cluster/maintenance', '"on"');
      arango.PUT('/_admin/cluster/maintenance', '"off"');
      // the old value is the reactivation time set by switching it on
      assertMatch(/deactivated by user '.*', old value: "\d{4}-\d{2}-\d{2}T/,
                  findLogMessage('supervision maintenance mode deactivated'));
    },

    testNumberOfServers: function () {
      const url = '/_admin/cluster/numberOfServers';
      const before = arango.GET(url).numberOfCoordinators;
      const target = numberOfCoordinators();
      try {
        arango.PUT(url, { numberOfCoordinators: target });
        // the old value comes from the coordinator's agency cache, which may
        // not have caught up with the first write yet
        let values;
        for (let i = 0; i < 20; ++i) {
          arango.DELETE('/_admin/log/entries');
          arango.PUT(url, { numberOfCoordinators: target });
          const message = findLogMessage('cluster server targets changed');
          const match = message.match(
            /old targets: (\{.*\}), new targets: (\{.*\})\s*$/);
          assertTrue(match !== null, message);
          values = { old: JSON.parse(match[1]), new: JSON.parse(match[2]) };
          if (values.old.numberOfCoordinators === target) {
            break;
          }
          require('internal').sleep(0.5);
        }
        assertEqual({ numberOfCoordinators: target }, values.old);
        assertEqual({ numberOfCoordinators: target }, values.new);
      } finally {
        arango.PUT(url, { numberOfCoordinators: before === undefined ? null : before });
      }
    },
  };
}

jsunity.run(SecurityLogClusterConfigurationChangesSuite);
return jsunity.done();
