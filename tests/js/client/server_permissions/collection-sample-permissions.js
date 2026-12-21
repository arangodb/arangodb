/*jshint globalstrict:false, strict:false */
/* global getOptions, runSetup */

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

const jsunity = require('jsunity');
const { assertEqual, assertFalse, fail } = jsunity.jsUnity.assertions;
const arangodb = require('@arangodb');
const db = arangodb.db;
const arango = arangodb.arango;
const errors = arangodb.errors;
let IM = global.instanceManager;

const testDb = 'UnitTestsSamplePermissionsDatabase';
const cn = 'UnitTestsSamplePermissions';
const password = 'testi';

if (getOptions === true) {
  return {
    'server.authentication': 'true',
    'server.jwt-secret': 'ThisIsAThirtyTwoByteJwtSecret123',
    'runSetup': true
  };
}

if (runSetup === true) {
  const users = require('@arangodb/users');
  db._createDatabase(testDb);
  db._useDatabase(testDb);
  const c = db._create(cn, { numberOfShards: 3 });
  const docs = [];
  for (let i = 0; i < 10; ++i) {
    docs.push({ _key: 'd' + i });
  }
  c.insert(docs);

  users.save('sample_ro', password);
  users.grantDatabase('sample_ro', testDb, 'ro');
  users.grantCollection('sample_ro', testDb, cn, 'ro');

  users.save('sample_none', password);
  users.grantDatabase('sample_none', testDb, 'ro');
  users.grantCollection('sample_none', testDb, cn, 'none');

  db._useDatabase('_system');
  return true;
}

function CollectionSamplePermissionsSuite() {
  const url = `/_api/collection/${cn}/sample`;

  return {
    tearDown: function () {
      arango.reconnect(IM.endpoint, '_system', 'root', '');
    },

    testReadOnlyAccessIsSufficient: function () {
      arango.reconnect(IM.endpoint, testDb, 'sample_ro', password);
      const res = arango.POST_RAW(url, { format: 'keys', count: 3, seed: '1' });
      assertEqual(200, res.code, JSON.stringify(res.parsedBody));
      assertFalse(res.parsedBody.error);
      assertEqual(3, res.parsedBody.result.length);
    },

    testNoCollectionAccessIsForbidden: function () {
      arango.reconnect(IM.endpoint, testDb, 'sample_none', password);
      const res = arango.POST_RAW(url, { format: 'keys', count: 3, seed: '1' });
      assertEqual(403, res.code, JSON.stringify(res.parsedBody));
      assertEqual(errors.ERROR_FORBIDDEN.code, res.parsedBody.errorNum);
    },

    testAqlWithReadOnlyAccess: function () {
      arango.reconnect(IM.endpoint, testDb, 'sample_ro', password);
      const keys = db._query('RETURN COLLECTION_SAMPLE(@cn, 3, "1")', { cn }).toArray()[0];
      assertEqual(3, keys.length);
    },

    // The collection is passed as a string, so the query does not check the
    // permission when it registers its collections. The function has to.
    testAqlWithoutCollectionAccessIsForbidden: function () {
      arango.reconnect(IM.endpoint, testDb, 'sample_none', password);
      try {
        db._query('RETURN COLLECTION_SAMPLE(@cn, 3, "1")', { cn });
        fail();
      } catch (err) {
        assertEqual(errors.ERROR_FORBIDDEN.code, err.errorNum, String(err));
      }
    },
  };
}

jsunity.run(CollectionSamplePermissionsSuite);
return jsunity.done();
