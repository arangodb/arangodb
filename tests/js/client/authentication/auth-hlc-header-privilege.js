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

const jsunity = require("jsunity");
const { assertEqual, assertTrue } = jsunity.jsUnity.assertions;
const arango = require("@arangodb").arango;
const db = require("internal").db;
const users = require("@arangodb/users");
const IM = require("@arangodb/test-helper").getInstanceInfo();

// "F----------" decodes to a far-future HLC timestamp (year ~2213)
const FAR_FUTURE = "F----------";

// separates present-day revisions from a clock pushed into the future
const SANE_YEAR_LIMIT = 2100;

function suite() {
  const dbA = "HlcReadOnlyDb";
  const coll = "c";

  const revYear = function(rev) {
    const r = db._query("RETURN DECODE_REV(@v)", { v: rev }).toArray()[0];
    assertTrue(r !== null && r.date !== undefined,
               "revision could not be decoded: " + rev);
    return parseInt(r.date.slice(0, 4), 10);
  };

  return {
    setUpAll: function() {
      IM.rememberConnection();
      db._createDatabase(dbA);
      db._useDatabase(dbA);
      db._create(coll);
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

    // A read-only user sends a far-future HLC value; it must be ignored, so a
    // subsequent write still produces a present-day revision id.
    testRegularUserCannotMoveHlc: function() {
      arango.reconnect(arango.getEndpoint(), dbA, "alice", "pw");
      const res = arango.GET_RAW(`/_db/${dbA}/_api/collection`,
                                 { "x-arango-hlc": FAR_FUTURE });
      assertEqual(200, res.code, JSON.stringify(res));
      IM.reconnectMe();

      // the next write must keep producing a present-day revision
      db._useDatabase(dbA);
      const doc = db._collection(coll).insert({});
      const year = revYear(doc._rev);
      assertTrue(year < SANE_YEAR_LIMIT,
                 "regular user moved the HLC: revision year " + year);
    },
  };
}

jsunity.run(suite);
return jsunity.done();
