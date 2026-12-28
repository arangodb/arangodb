/*jshint globalstrict:false, strict:false */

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

// SEC-129: a replication batch can be used only by the user and database
// that created it.

const jsunity = require("jsunity");
const { assertEqual } = jsunity.jsUnity.assertions;
const arango = require("@arangodb").arango;
const db = require("internal").db;
const users = require("@arangodb/users");
const IM = require("@arangodb/test-helper").getInstanceInfo();
const NOT_FOUND = require("internal").errors.ERROR_CURSOR_NOT_FOUND.code;

function replicationBatchScopeSuite() {
  const dbA = "BatchScopeA";
  const dbB = "BatchScopeB";
  const owner = "batch-owner";
  const reader = "batch-reader";
  const password = "pw";

  const login = (database, user) => {
    arango.reconnect(arango.getEndpoint(), database, user, password);
  };

  const createBatch = (database) => {
    return arango.POST_RAW(`/_db/${database}/_api/replication/batch`, { ttl: 120 });
  };

  const extendBatch = (database, id) => {
    return arango.PUT_RAW(`/_db/${database}/_api/replication/batch/${id}`, { ttl: 120 });
  };

  const deleteBatch = (database, id) => {
    return arango.DELETE_RAW(`/_db/${database}/_api/replication/batch/${id}`);
  };

  const inventoryBatch = (database, id) => {
    return arango.GET_RAW(
      `/_db/${database}/_api/replication/inventory?batchId=${id}`);
  };

  return {
    setUpAll: function () {
      IM.rememberConnection();
      db._createDatabase(dbA);
      db._createDatabase(dbB);
      users.save(owner, password);
      users.save(reader, password);
      users.grantDatabase(owner, dbA, "ro");
      users.grantDatabase(owner, dbB, "ro");
      users.grantDatabase(reader, dbA, "ro");
      users.grantDatabase(reader, dbB, "ro");
    },

    tearDownAll: function () {
      IM.reconnectMe();
      db._useDatabase("_system");
      [dbA, dbB].forEach((name) => {
        try {
          db._dropDatabase(name);
        } catch (err) {}
      });
      [owner, reader].forEach((name) => {
        try {
          users.remove(name);
        } catch (err) {}
      });
    },

    testOtherUserAndDatabaseCannotExtendOrDelete: function () {
      login(dbA, owner);
      const created = createBatch(dbA);
      assertEqual(200, created.code, JSON.stringify(created));
      const id = created.parsedBody.id;

      login(dbB, reader);
      const extend = extendBatch(dbB, id);
      assertEqual(404, extend.code, JSON.stringify(extend));
      assertEqual(NOT_FOUND, extend.parsedBody.errorNum, JSON.stringify(extend));

      const remove = deleteBatch(dbB, id);
      assertEqual(404, remove.code, JSON.stringify(remove));
      assertEqual(NOT_FOUND, remove.parsedBody.errorNum, JSON.stringify(remove));

      login(dbA, owner);
      const stillThere = extendBatch(dbA, id);
      assertEqual(204, stillThere.code, JSON.stringify(stillThere));
      const removed = deleteBatch(dbA, id);
      assertEqual(204, removed.code, JSON.stringify(removed));
    },

    testSameDatabaseOtherUserCannotExtendOrDelete: function () {
      login(dbA, owner);
      const created = createBatch(dbA);
      assertEqual(200, created.code, JSON.stringify(created));
      const id = created.parsedBody.id;

      login(dbA, reader);
      const extend = extendBatch(dbA, id);
      assertEqual(404, extend.code, JSON.stringify(extend));
      assertEqual(NOT_FOUND, extend.parsedBody.errorNum, JSON.stringify(extend));

      const remove = deleteBatch(dbA, id);
      assertEqual(404, remove.code, JSON.stringify(remove));
      assertEqual(NOT_FOUND, remove.parsedBody.errorNum, JSON.stringify(remove));

      login(dbA, owner);
      const stillThere = extendBatch(dbA, id);
      assertEqual(204, stillThere.code, JSON.stringify(stillThere));
      const removed = deleteBatch(dbA, id);
      assertEqual(204, removed.code, JSON.stringify(removed));
    },

    testSameUserOtherDatabaseCannotExtendOrDelete: function () {
      login(dbA, owner);
      const created = createBatch(dbA);
      assertEqual(200, created.code, JSON.stringify(created));
      const id = created.parsedBody.id;

      login(dbB, owner);
      const extend = extendBatch(dbB, id);
      assertEqual(404, extend.code, JSON.stringify(extend));
      assertEqual(NOT_FOUND, extend.parsedBody.errorNum, JSON.stringify(extend));

      const remove = deleteBatch(dbB, id);
      assertEqual(404, remove.code, JSON.stringify(remove));
      assertEqual(NOT_FOUND, remove.parsedBody.errorNum, JSON.stringify(remove));

      login(dbA, owner);
      const stillThere = extendBatch(dbA, id);
      assertEqual(204, stillThere.code, JSON.stringify(stillThere));
      const removed = deleteBatch(dbA, id);
      assertEqual(204, removed.code, JSON.stringify(removed));
    },

    testOtherUserCannotUseBatch: function () {
      login(dbA, owner);
      const created = createBatch(dbA);
      assertEqual(200, created.code, JSON.stringify(created));
      const id = created.parsedBody.id;

      login(dbA, reader);
      const denied = inventoryBatch(dbA, id);
      assertEqual(404, denied.code, JSON.stringify(denied));
      assertEqual(NOT_FOUND, denied.parsedBody.errorNum, JSON.stringify(denied));

      login(dbB, owner);
      const otherDb = inventoryBatch(dbB, id);
      assertEqual(404, otherDb.code, JSON.stringify(otherDb));
      assertEqual(NOT_FOUND, otherDb.parsedBody.errorNum, JSON.stringify(otherDb));

      login(dbA, owner);
      const allowed = inventoryBatch(dbA, id);
      assertEqual(200, allowed.code, JSON.stringify(allowed));
      const removed = deleteBatch(dbA, id);
      assertEqual(204, removed.code, JSON.stringify(removed));
    },
  };
}

jsunity.run(replicationBatchScopeSuite);
return jsunity.done();
