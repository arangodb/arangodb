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

// SEC-132: the x-arango-hlc header is reserved for cluster-internal (superuser)
// traffic. A regular authenticated user that sends it must be rejected with a
// 403, so it can never move the server's global hybrid logical clock.
//
// Keep out of the public PR until the advisory is published (as with COR-1342).

const jsunity = require("jsunity");
const { assertEqual, assertTrue } = jsunity.jsUnity.assertions;
const arango = require("@arangodb").arango;
const internal = require("internal");
const db = internal.db;
const users = require("@arangodb/users");
const IM = require("@arangodb/test-helper").getInstanceInfo();

// An arbitrary (well-formed) HLC timestamp value.
const ARBITRARY_HLC = "Mz9_Ab-X012";

function coordinatorEndpoints() {
  return IM.arangods
    .filter((d) => d.instanceRole.toLowerCase() === "coordinator")
    .map((d) => d.endpoint);
}

// a freshly created user may not have propagated to every coordinator yet, so
// retry the authenticated reconnect until it succeeds
function reconnectAs(endpoint, database, user, pw) {
  const deadline = internal.time() + 30;
  while (true) {
    try {
      arango.reconnect(endpoint, database, user, pw);
      return;
    } catch (err) {
      if (internal.time() > deadline) {
        throw err;
      }
      internal.sleep(0.5);
    }
  }
}

function suite() {
  const dbA = "HlcReadOnlyDb";
  const coll = "c";

  return {
    setUpAll: function() {
      IM.rememberConnection();
      db._createDatabase(dbA);
      db._useDatabase(dbA);
      const c = db._create(coll);
      for (let i = 0; i < 5; ++i) {
        c.insert({});
      }
      db._useDatabase("_system");
      users.save("alice", "pw");
      users.grantDatabase("alice", dbA, "ro");
    },

    tearDownAll: function() {
      IM.reconnectMe();
      db._useDatabase("_system");
      db._dropDatabase(dbA);
      users.remove("alice");
    },

    // A read-only user that sends the x-arango-hlc header must be rejected.
    testRegularUserSendingHlcHeaderIsRejected: function() {
      arango.reconnect(arango.getEndpoint(), dbA, "alice", "pw");
      const res = arango.GET_RAW(`/_db/${dbA}/_api/collection`,
                                 { "x-arango-hlc": ARBITRARY_HLC });
      assertEqual(403, res.code, JSON.stringify(res));
      IM.reconnectMe();
    },

    // A regular user's request that one coordinator forwards to another must
    // still succeed: the forward must not carry an x-arango-hlc header (which
    // would otherwise be rejected on the receiving coordinator). Create an
    // open cursor on one coordinator, then advance it via a second one.
    testForwardedRequestFromRegularUserIsNotRejected: function() {
      const coordinators = coordinatorEndpoints();
      if (!internal.isCluster() || coordinators.length < 2) {
        return;
      }

      reconnectAs(coordinators[0], dbA, "alice", "pw");
      const created = arango.POST_RAW(
          `/_db/${dbA}/_api/cursor`,
          { query: `FOR d IN ${coll} RETURN d`, batchSize: 2 });
      assertEqual(201, created.code, JSON.stringify(created));
      assertTrue(created.parsedBody.hasMore, JSON.stringify(created.parsedBody));
      const cursorId = created.parsedBody.id;

      // advance from the other coordinator -> forwarded back to the first
      reconnectAs(coordinators[1], dbA, "alice", "pw");
      const advanced =
          arango.POST_RAW(`/_db/${dbA}/_api/cursor/${cursorId}`, {});
      assertEqual(200, advanced.code, JSON.stringify(advanced));
      IM.reconnectMe();
    },
  };
}

jsunity.run(suite);
return jsunity.done();
