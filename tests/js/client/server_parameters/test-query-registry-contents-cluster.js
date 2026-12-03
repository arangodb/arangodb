/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global getOptions, fail */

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

'use strict';
const jsunity = require('jsunity');
const {assertEqual, assertTrue, assertFalse, assertNotEqual, assertMatch} = jsunity.jsUnity.assertions;
const arangodb = require('@arangodb');
const arango = arangodb.arango;
const db = arangodb.db;
let IM = global.instanceManager;

const jwtSecret = 'ThisIsAThirtyTwoByteJwtSecret123';

if (getOptions === true) {
  return {
    'server.authentication': 'true',
    'server.jwt-secret': jwtSecret,
  };
}

const start = (new Date()).toISOString();

function RegistrySuite() { 
  const cn = "UnitTests";
  
  return {
    setUpAll: function () {
      IM.rememberConnection();
      let c = db._create(cn, {numberOfShards: 1, replicationFactor: 1});
      let docs = [];
      for (let i = 0; i < 5000; ++i) {
        docs.push({});
      }
      c.insert(docs);
    },

    tearDownAll: function () {
      IM.reconnectMe(false);
      db._drop(cn);
    },
    
    testRegistryContents: function () {
      const qs = `FOR doc IN ${cn} RETURN doc`;

      // note: async-prefetch disabled here so that we know that no engines
      // are opened when we read from the query registry
      let query = db._createStatement({ query: qs, options: { stream: true, optimizer: { rules: ["-async-prefetch"] } } }).execute();

      try {
        let result = arango.GET_RAW("/_api/query/registry");
        assertEqual(result.code, 403, JSON.stringify(result));
        IM.reconnectMe(true);
        result = arango.GET("/_api/query/registry").queries;
        assertTrue(Array.isArray(result));

        let q = result.filter((q) => q.queryString === qs);
        assertEqual(1, q.length);

        assertEqual("number", typeof q[0].id, q);
        assertEqual(600, q[0].timeToLive);
        assertTrue(q[0].expires >= start, q);
        assertEqual(1, q[0].numEngines);
        assertEqual(0, q[0].numOpen);
        assertEqual(0, q[0].errorCode);
        assertFalse(q[0].isTombstone);
        assertFalse(q[0].finished);
        assertEqual(qs, q[0].queryString);
        assertEqual(db._name(), q[0].database);
        assertFalse(q[0].killed, q);
        assertTrue(q[0].startTime >= start, q);
        assertMatch(/^PRMR-/, q[0].serverId);

        // collections
        const shards = db[cn].shards();

        assertTrue(Array.isArray(q[0].collections, q));
        assertEqual(1, q[0].collections.length);
        assertEqual(shards[0], q[0].collections[0].name, q);
        assertEqual("read", q[0].collections[0].access, q);

        // engines
        assertTrue(Array.isArray(q[0].engines, q));
        assertEqual(1, q[0].engines.length);
        assertFalse(q[0].engines[0].isOpen, q);
        assertEqual("execution", q[0].engines[0].type, q);
      } finally {
        IM.reconnectMe(false);
        query.dispose();
      }
    },

  };
}

jsunity.run(RegistrySuite);
return jsunity.done();
