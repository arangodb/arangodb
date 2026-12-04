/* jshint globalstrict:false, strict:false */
/* global assertEqual, assertFalse, assertTrue */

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

  return {
    testReportFailsPassingTest: function () {
      let runner = runnerWith([report], {status: true, failed: 0, total: 1, message: ''});
      runner.attachNewSanitizerReports(te);
      const result = runner.results[te];
      assertFalse(result.status);
      assertEqual(1, result.failed);
      assertTrue(result.message.includes('WARNING: ThreadSanitizer: data race (pid=355)'), result.message);
    },

    testReportAddsToFailuresOfFailingTest: function () {
      let runner = runnerWith([report], {status: false, failed: 2, total: 3, message: 'assertion failed'});
      runner.attachNewSanitizerReports(te);
      const result = runner.results[te];
      assertFalse(result.status);
      assertEqual(3, result.failed);
    },

    testReportCountsFailureOfReplyWithoutCount: function () {
      let runner = runnerWith([report], {status: false, message: {unexpected: 'reply'}});
      runner.attachNewSanitizerReports(te);
      assertEqual(1, runner.results[te].failed);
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
