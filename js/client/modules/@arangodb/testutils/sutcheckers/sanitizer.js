/* jshint strict: false, sub: true */
'use strict';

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

// //////////////////////////////////////////////////////////////////////////////
// / @brief attaches sanitizer reports written during a test to its result.
// /        Doesn't fail the test: reports are already accounted for once the
// /        server exits.
// //////////////////////////////////////////////////////////////////////////////

function formatReport({instance, pid, reports}) {
  let text = `\nSanitizer report of ${instance} (PID ${pid}):`;
  for (const [fileName, lines] of Object.entries(reports)) {
    text += `\n${fileName}:\n${lines.join('\n')}`;
  }
  return text;
}

exports.checker = class {
  constructor(runner) {
    this.runner = runner;
    this.name = 'sanitizer';
  }
  setUp(te) { return true; }
  runCheck(te) {
    const reports = this.runner.instanceManager.getNewSanitizerReports();
    if (reports !== null) {
      let result = this.runner.results[this.runner.translateResult(te)];
      result.message = (result.message || '') + reports.map(formatReport).join('');
    }
    return true;
  }
};
