/* jshint globalstrict:true, strict:true, maxlen: 5000 */
/* global assertTrue, assertFalse, assertEqual, assertMatch, arango */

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
const internal = require("internal");
const db = internal.db;
const url = require('url');
const _ = require("lodash");

const cn = "UnitTestsQueries";
let IM = global.instanceManager;

function TransactionCommitAbortOverwhelmSuite () {
  'use strict';

  let testFunc = (cb) => {
    // create write transaction
    let trx = db._createTransaction({
      collections: { write: "d" }
    });

    try {
      // write 5 documents
      trx.collection('d').insert([{}, {}, {}, {}, {}]);

      const [shard, servers] = Object.entries(db.c.shards(true))[0];

      // trigger move shard
      let jobID = IM.moveShard(cn, "c", shard, servers[0], servers[1], -1);
      IM.waitForAgencyJob(jobID, 60, "move shard", "Pending");
      // create many small writes to e f and g
      const header = {"X-Arango-Async": "store"};
      for (let i = 0; i < 1000; i++) {
        arango.POST(`/_api/document/e`, {}, header);
        arango.POST(`/_api/document/f`, {}, header);
        arango.POST(`/_api/document/g`, {}, header);
      }

      let result = cb(trx);
      trx = null;
    } finally {
      if (trx !== null) {
        trx.abort();
      }
    }
  };

  // Waits, deliberately without a timeout, until the async job has finished, and
  // returns the response of the original request.
  let waitForJobResult = (id) => {
    while (true) {
      const res = arango.PUT_RAW(`/_api/job/${id}`, {});
      if (res.code !== 204) {
        // only the response of a finished job carries its id. without it, the
        // job API itself has failed, e.g. because the job is unknown.
        assertEqual(id, res.headers["x-arango-async-id"], res);
        return res;
      }
      internal.sleep(0.1);
    }
  };

  // Floods the scheduler queue with async inserts into "d", which block while an
  // exclusive trx on "d" is running. Returns the ids of the accepted jobs.
  let floodWithBlockedInserts = () => {
    let ids = [];
    for (let i = 0; i < 3000; i++) {
      const res = arango.POST_RAW(`/_api/document/d`, {}, {"X-Arango-Async": "store"});
      if (res.code === 202) {
        ids.push(res.headers["x-arango-async-id"]);
      } else {
        // the server may reject requests if its queue is full
        assertEqual(503, res.code, res);
      }
    }
    return ids;
  };

  // Waits for all given insert jobs and returns how many of them succeeded.
  // Blocked inserts may legitimately fail on slow (e.g. sanitizer) builds, for
  // example by running into a lock timeout.
  let waitForSuccessfulInserts = (ids) => {
    return ids.map(waitForJobResult)
      .filter((res) => res.code === 201 || res.code === 202).length;
  };

  return {
    setUp: function () {
      db._createDatabase(cn);
      db._useDatabase(cn);

      db._create("c", {numberOfShards: 5, replicationFactor: 2});
      db._create("d", {distributeShardsLike: "c"});
      db._create("e", {distributeShardsLike: "c"});
      db._create("f", {distributeShardsLike: "c"});
      db._create("g", {distributeShardsLike: "c"});
    },

    tearDown: function () {
      db._useDatabase('_system');
      db._dropDatabase(cn);
    },

    testManyBlockingTransactions : function () {
      const header = {"X-Arango-Async": "store"};

      // start many exclusive trx. they will all block each other except
      // for one of the time that can operate.
      let ids = {};
      for (let i = 0; i < 100; ++i) {
        let res = arango.POST_RAW(`/_api/transaction/begin`, { collections: { exclusive: "d" }, skipFastLockRound: true }, header);
        assertFalse(res.error, res);
        assertEqual(202, res.code);
        ids[res.headers["x-arango-async-id"]] = true;
      }

      try {
        // give this 100 seconds to complete
        const end = internal.time() + 100;
        while (internal.time() <= end) {
          let keys = Object.keys(ids);

          if (keys.length === 0) {
            // done!
            break;
          }

          let found = false;
          keys.forEach((key) => {
            if (found) {
              return;
            }
            let res = arango.PUT_RAW(`/_api/job/${key}`, {});
            if (res.code === 201) {
              // job started.
              assertFalse(res.error, res);
              assertEqual(201, res.code, res);
              // transaction must have started successfully
              let trxId = res.parsedBody.result.id;
              assertMatch(/^\d+$/, trxId, res);
              // don't query status of this job anymore
              delete ids[key];

              // insert 100 docs into the collection inside the transaction
              let cursor = arango.POST_RAW(`/_api/cursor`, {query: "FOR i IN 1..100 INSERT {} INTO d"}, {"x-arango-trx-id": trxId});
              assertFalse(cursor.error, cursor);
              assertEqual(201, cursor.code, cursor);
              assertEqual([], cursor.parsedBody.result, cursor);

              // commit the transaction
              let commit = arango.PUT_RAW(`/_api/transaction/${trxId}`, {}, {"x-arango-trx-id": trxId});

              assertFalse(commit.error, commit);
              assertEqual(200, commit.code, commit);

              found = true;
            } else {
              // job not yet started
              assertEqual(204, res.code, res);
            }
          });

          // wait a bit for next transaction to acquire the lock, and then try again
          internal.sleep(0.001);
        }
      } catch (err) {
        // abort all write transactions that we have started and that may still
        // be lingering around
        arango.DELETE("/_api/transaction/write", {});
        // rethrow original error
        throw err;
      }
    },

    testQueryNotBlockedForAlreadyStartedTransaction : function () {
      // start an exclusive trx
      let trx = db._createTransaction({
        collections: { exclusive: "d" }
      });

      try {
        const ids = floodWithBlockedInserts();

        // run an AQL query in the transaction - this must make progress
        trx.query("FOR i IN 1..1000 INSERT {} INTO d");

        trx.commit();
        trx = null;

        const inserted = waitForSuccessfulInserts(ids);
        assertEqual(1000 + inserted, db._collection("d").count());
      } finally {
        if (trx !== null) {
          trx.commit();
        }
      }
    },

    testInsertNotBlockedForAlreadyStartedTransaction : function () {
      // start an exclusive trx
      let trx = db._createTransaction({
        collections: { exclusive: "d" }
      });

      try {
        const ids = floodWithBlockedInserts();

        for (let i = 0; i < 1000; i++) {
          // insert multiple documents in the transaction - this must make progress
          trx.collection("d").insert({});
        }

        trx.commit();
        trx = null;

        const inserted = waitForSuccessfulInserts(ids);
        assertEqual(1000 + inserted, db._collection("d").count());
      } finally {
        if (trx !== null) {
          trx.commit();
        }
      }
    },

    testCommitNotAffectedByOverwhelm : function () {
      testFunc((trx) => {
        let result = trx.commit();
        assertEqual("committed", result.status);
        return result;
      });
    },

    testAbortNotAffectedByOverwhelm : function () {
      testFunc((trx) => {
        let result = trx.abort();
        assertEqual("aborted", result.status);
        return result;
      });
    },

    testAqlNotAffectedByOverwhelm : function () {
      testFunc((trx) => {
        let result = trx.query("FOR i IN 1..1000 INSERT {} INTO d RETURN 1").toArray();
        assertEqual(1000, result.length);
        result = trx.commit();
        assertEqual("committed", result.status);
        return result;
      });
    },
  };
}

jsunity.run(TransactionCommitAbortOverwhelmSuite);
return jsunity.done();
