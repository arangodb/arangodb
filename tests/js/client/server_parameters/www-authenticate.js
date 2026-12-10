/*jshint globalstrict:false, strict:false */
/* global getOptions, print */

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
    'server.authentication': 'true',
    'server.jwt-secret': 'ThisIsAThirtyTwoByteJwtSecret123',
  };
}
const jsunity = require('jsunity');
const {assertEqual, assertTrue, assertFalse, assertNotEqual} = jsunity.jsUnity.assertions;
const crypto = require('@arangodb/crypto');
const protocols = ["tcp", "h2"];
const users = require("@arangodb/users");
const arango = require('@arangodb').arango;
const db = require('internal').db;
let maintainerMode = require('internal').db._version(true)['details']['maintainer-mode'];
const user = "testUser";
let IM = global.instanceManager;

function HttpAuthenticateSuite() {

  return {

    setUp: function() {
      IM.rememberConnection();
      users.save(user, "");
      users.grantDatabase(user, '_system', 'rw');
    },

    tearDown: function() {
      IM.reconnectMe();
      users.remove(user);
    },

    testAuthorized: function() {
      const jwtSecret = 'ThisIsAThirtyTwoByteJwtSecret123';
      const jwtRoot = crypto.jwtEncode(jwtSecret, {
        "preferred_username": "root",
        "iss": "arangodb",
        "exp": Math.floor(Date.now() / 1000) + 3600
      }, 'HS256');
      protocols.forEach(protocol => {
        print(`connecting with ${protocol}`);
        arango.reconnect(IM.endpoint.replace(/^[a-zA-Z0-9\+]+:/, protocol + ':'), db._name(), user, "");
        let result = arango.GET_RAW("/_api/version", {"bearer": jwtRoot});
        assertEqual(200, result.code, JSON.stringify(result));
        assertFalse(result.headers.hasOwnProperty('www-authenticate'), JSON.stringify(result));
      });
    },
  };
}

if (maintainerMode) {
  jsunity.run(HttpAuthenticateSuite);
}
return jsunity.done();
