/* jshint globalstrict:false, strict:false */
/* global assertEqual, assertFalse, assertTrue */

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
const {testRunner} = require('@arangodb/testutils/testrunner');

function attachNewSanitizerReportsSuite() {
  const te = 'tests/js/client/some-test.js';
  const report = {
    instance: 'dbserver - 7024',
    pid: 355,
    reports: {'/tmp/dbserver_0/tsan.log.arangod.355': ['WARNING: ThreadSanitizer: data race (pid=355)']},
  };

  // the constructor needs a full test environment; the method under test
  // only uses the instance manager and the results
  function runnerWith(newReports, result) {
    let runner = Object.create(testRunner.prototype);
    runner.instanceManager = {getNewSanitizerReports: () => newReports};
    runner.results = {[te]: result};
    return runner;
  }

  const reportLine = 'WARNING: ThreadSanitizer: data race (pid=355)';

  return {
    // status false plus a message already makes the JUnit XML count an error;
    // adding to failed would claim a failed test case that never ran
    testReportFailsPassingTestWithoutTouchingCounts: function () {
      let runner = runnerWith([report], {status: true, failed: 0, total: 1, message: ''});
      runner.attachNewSanitizerReports(te);
      const result = runner.results[te];
      assertFalse(result.status);
      assertEqual(0, result.failed);
      assertEqual(1, result.total);
      assertTrue(result.message.includes(reportLine), result.message);
    },

    testReportKeepsCountsOfFailingTest: function () {
      let runner = runnerWith([report], {status: false, failed: 2, total: 3, message: 'assertion failed'});
      runner.attachNewSanitizerReports(te);
      const result = runner.results[te];
      assertFalse(result.status);
      assertEqual(2, result.failed);
      assertEqual(3, result.total);
      assertTrue(result.message.startsWith('assertion failed'), result.message);
    },

    testReportIsAppendedToBodyOfReplyWithoutStatus: function () {
      let runner = runnerWith([report], {status: false, message: {code: 500, body: 'server said no'}});
      runner.attachNewSanitizerReports(te);
      const message = runner.results[te].message;
      assertEqual(500, message.code);
      assertTrue(message.body.startsWith('server said no'), message.body);
      assertTrue(message.body.includes(reportLine), message.body);
    },

    testReportIsAppendedToOtherReplyWithoutStatus: function () {
      let runner = runnerWith([report], {status: false, message: {unexpected: 'reply'}});
      runner.attachNewSanitizerReports(te);
      const message = runner.results[te].message;
      assertTrue(message.startsWith('{"unexpected":"reply"}'), message);
      assertTrue(message.includes(reportLine), message);
    },

    testUnhealthyResultKeepsAttachedReport: function () {
      let runner = runnerWith([report], {status: false, message: 'reply'});
      runner.attachNewSanitizerReports(te);
      runner.setUnhealthyResult(te);
      const message = runner.results[te].FATAL.message;
      assertTrue(message.startsWith('Instance not healthy!'), message);
      assertTrue(message.includes(reportLine), message);
    },

    testNoReportKeepsResult: function () {
      let runner = runnerWith(null, {status: true, failed: 0, total: 1, message: ''});
      runner.attachNewSanitizerReports(te);
      assertEqual({status: true, failed: 0, total: 1, message: ''}, runner.results[te]);
    },
  };
}

jsunity.run(attachNewSanitizerReportsSuite);
return jsunity.done();
