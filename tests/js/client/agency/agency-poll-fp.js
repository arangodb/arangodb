/*jshint globalstrict:false, strict:true */
/*global assertEqual, assertTrue */

// Agent::poll() must not miss a commit that happens between its
// "already committed?" check and the registration of its promise.
// The failure point "Agent::poll::delay" sleeps 2s exactly in that gap.

const jsunity = require("jsunity");
const request = require("@arangodb/request");
const { wait } = require("internal");

const failurePoint = "Agent::poll::delay";

function agencyPollSuite() {
  'use strict';

  const agents = global.instanceManager.arangods.filter(a => a.isRole("agent"));

  function leaderUrl() {
    const config = request({url: agents[0].url + "/_api/agency/config", method: "GET"}).json;
    const endpoint = config.configuration.pool[config.leaderId];
    const leader = agents.find(a => endpoint.endsWith(":" + a.port));
    assertTrue(leader !== undefined, "no agent matches leader endpoint " + endpoint);
    return leader.url;
  }

  // Write one entry, return its raft index.
  function writeOne(leader) {
    const res = request({url: leader + "/_api/agency/write", method: "POST",
                         body: JSON.stringify([[{"/bts2634": {"op": "increment"}}]])});
    assertEqual(200, res.statusCode, res.body);
    return res.json.results[0];
  }

  return {
    tearDown: function () {
      global.instanceManager.debugClearFailAt(failurePoint, "agent");
    },

    testPollIsAnsweredByCommitDuringRegistration: function () {
      const leader = leaderUrl();
      const ci = writeOne(leader);

      // Every poll that has to wait now sleeps 2s before it registers.
      global.instanceManager.debugSetFailAt(failurePoint, "agent");

      // Start a poll for the next index as an async job.
      let res = request({url: leader + "/_api/agency/poll?index=" + (ci + 1) + "&timeout=30",
                         method: "GET", headers: {"x-arango-async": "store"}});
      assertEqual(202, res.statusCode);
      const job = res.headers["x-arango-async-id"];

      // The poll is now inside its 2s sleep. Commit ci+1 right in the gap.
      wait(1.0);
      assertEqual(ci + 1, writeOne(leader));

      // Fixed: answered by that commit, ~1s from now.
      // Bug: nothing wakes it, it would only return at its 30s timeout.
      let done = false;
      for (let i = 0; i < 30 && !done; ++i) {  // 15s
        res = request({url: leader + "/_api/job/" + job, method: "GET"});
        done = (res.statusCode !== 204);  // 204 = still running
        if (!done) {
          wait(0.5);
        }
      }
      assertEqual(200, res.statusCode,
                  "poll for index " + (ci + 1) + " is still unanswered 15s after that index was committed");

      // Fetch the poll's answer and check that it contains the entry.
      res = request({url: leader + "/_api/job/" + job, method: "PUT"});
      assertEqual(200, res.statusCode);
      const result = res.json.result;
      assertEqual(ci + 1, result.log[0].index);
    },
  };
}

jsunity.run(agencyPollSuite);
return jsunity.done();
