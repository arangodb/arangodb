/*jshint globalstrict:false, strict:false */
/* global arango, assertEqual, assertTrue, assertMatch, assertNotUndefined */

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

// Configuration changes must be logged with both the old and the new value.
// The in-memory log buffer truncates messages to 512 bytes, so only messages
// whose old and new values fit into that are checked in full.
function SecurityLogConfigurationChangesSuite() {
  'use strict';

  const findLogMessage = (search) => {
    const res = arango.GET('/_admin/log/entries?upto=info&search=' +
                           encodeURIComponent(search));
    assertEqual(1, res.messages.length, JSON.stringify(res));
    return res.messages[0].message;
  };

  const extractOldAndNew = (message, what) => {
    const match = message.match(
      new RegExp(`old ${what}: (\\{.*\\}), new ${what}: (\\{.*\\})\\s*$`));
    assertTrue(match !== null, message);
    return { old: JSON.parse(match[1]), new: JSON.parse(match[2]) };
  };

  return {
    setUp: function () {
      arango.DELETE('/_admin/log/entries');
    },

    testTtlProperties: function () {
      const before = arango.GET('/_api/ttl/properties').result;
      try {
        arango.PUT('/_api/ttl/properties',
                   { frequency: before.frequency + 1000 });
        const values = extractOldAndNew(
          findLogMessage('ttl index background thread properties changed'),
          'properties');
        assertEqual(before.frequency, values.old.frequency);
        assertEqual(before.frequency + 1000, values.new.frequency);
      } finally {
        arango.PUT('/_api/ttl/properties', { frequency: before.frequency });
      }
    },

    testQueryTrackingProperties: function () {
      const before = arango.GET('/_api/query/properties');
      try {
        arango.PUT('/_api/query/properties',
                   { maxSlowQueries: before.maxSlowQueries + 1 });
        const values = extractOldAndNew(
          findLogMessage('query tracking properties of database'),
          'properties');
        assertEqual(before.maxSlowQueries, values.old.maxSlowQueries);
        assertEqual(before.maxSlowQueries + 1, values.new.maxSlowQueries);
      } finally {
        arango.PUT('/_api/query/properties',
                   { maxSlowQueries: before.maxSlowQueries });
      }
    },

    testQueryCacheProperties: function () {
      const before = arango.GET('/_api/query-cache/properties');
      try {
        arango.PUT('/_api/query-cache/properties',
                   { maxResults: before.maxResults + 1 });
        const values = extractOldAndNew(
          findLogMessage('aql query results cache properties changed'),
          'properties');
        assertEqual(before.maxResults, values.old.maxResults);
        assertEqual(before.maxResults + 1, values.new.maxResults);
      } finally {
        arango.PUT('/_api/query-cache/properties',
                   { maxResults: before.maxResults });
      }
    },

    testServerMode: function () {
      assertEqual('default', arango.GET('/_admin/server/mode').mode);
      try {
        arango.PUT('/_admin/server/mode', { mode: 'readonly' });
        assertMatch(/server mode changed from 'default' to 'readonly'/,
                    findLogMessage('server mode changed'));
      } finally {
        arango.PUT('/_admin/server/mode', { mode: 'default' });
      }
    },

    testStructuredLogParams: function () {
      const before = arango.GET('/_admin/log/structured');
      const param = 'database';
      const wasEnabled = before[param] === true;
      try {
        arango.PUT('/_admin/log/structured', { [param]: !wasEnabled });
        const values = extractOldAndNew(
          findLogMessage('structured log parameters changed'), 'parameters');
        assertEqual(wasEnabled, values.old[param] === true);
        assertEqual(!wasEnabled, values.new[param] === true);
      } finally {
        arango.PUT('/_admin/log/structured', { [param]: wasEnabled });
      }
    },

    testLogLevels: function () {
      const before = arango.GET('/_admin/log/level');
      assertNotUndefined(before.ttl);
      const newLevel = before.ttl === 'DEBUG' ? 'INFO' : 'DEBUG';
      try {
        arango.PUT('/_admin/log/level', { ttl: newLevel });
        // the message is truncated in the log buffer, see above
        assertMatch(/old log levels: \{/,
                    findLogMessage('log levels changed by user'));
      } finally {
        arango.PUT('/_admin/log/level', { ttl: before.ttl });
      }
    },

    testLogLevelsReset: function () {
      const before = arango.GET('/_admin/log/level');
      try {
        arango.DELETE('/_admin/log/level');
        assertMatch(/old log levels: \{/,
                    findLogMessage('log levels reset to defaults'));
      } finally {
        arango.PUT('/_admin/log/level', before);
      }
    },
  };
}

jsunity.run(SecurityLogConfigurationChangesSuite);
return jsunity.done();
