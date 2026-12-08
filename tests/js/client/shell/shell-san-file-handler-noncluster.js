/* jshint globalstrict:false, strict:false */
/* global assertEqual, assertTrue, assertFalse, assertNull */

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
const fs = require('fs');
const {formatReportTimestampLine, sanHandler} = require('@arangodb/testutils/san-file-handler');

function sanitizerReportTimestampSuite() {
  const summary = 'SUMMARY: ThreadSanitizer: data race /root/project/arangod/Transaction/Manager.cpp:1120 in operator()';

  return {
    testConvertsEpochMicrosecondsToUtcWithMicrosecondPrecision: function () {
      assertEqual(`2026-12-04T08:00:39.885392Z\t${summary}`,
                  formatReportTimestampLine(`1796371239885392\t${summary}`));
    },

    testKeepsLeadingZerosOfSubMillisecondPart: function () {
      assertEqual(`2026-12-04T08:00:39.000007Z\t${summary}`,
                  formatReportTimestampLine(`1796371239000007\t${summary}`));
    },

    testLeavesLineWithoutTimestampUnchanged: function () {
      assertEqual(summary, formatReportTimestampLine(summary));
    },

    testLeavesLineWithNonNumericTimestampUnchanged: function () {
      const line = `17963712x9885392\t${summary}`;
      assertEqual(line, formatReportTimestampLine(line));
    },

    testLeavesLineWithOutOfRangeTimestampUnchanged: function () {
      const line = `179637123988539217963712\t${summary}`;
      assertEqual(line, formatReportTimestampLine(line));
    },
  };
}

function sanHandlerTimestampSuite() {
  const pid = 4711;
  const summary = 'SUMMARY: ThreadSanitizer: data race';
  const rawLine = `1796371239885392\t${summary}`;
  const dateLine = `2026-12-04T08:00:39.885392Z\t${summary}`;
  let rootDir;
  let upstreamDir;
  let handler;

  return {
    setUp: function () {
      rootDir = fs.getTempFile('sanHandler', false);
      fs.makeDirectoryRecursive(rootDir);
      upstreamDir = fs.join(rootDir, 'upstream');
      fs.makeDirectoryRecursive(upstreamDir);
      handler = new sanHandler('arangod', {
        isSan: true,
        sanOptions: {TSAN_OPTIONS: {log_path: fs.join(upstreamDir, 'tsan.log')}},
        isCov: false,
        covOptions: {}
      });
      handler.detectLogfiles(rootDir, rootDir);
      fs.write(fs.join(rootDir, `sanitizer_reports.log.${pid}`), `${rawLine}\n`);
    },

    tearDown: function () {
      fs.removeDirectoryRecursive(rootDir, true);
    },

    testUpstreamDirIsWhereSanitizerLogsArePublished: function () {
      assertEqual(upstreamDir, handler.upstreamDir());
    },

    testNewReportLinesShowDates: function () {
      const reports = handler.readNewReportLines(pid);
      assertEqual([dateLine], reports[fs.join(rootDir, `sanitizer_reports.log.${pid}`)]);
    },

    // fetchReportTimestamps rather than fetchSanFileAfterExit: the latter
    // registers the report in the module-global count the runner fails on
    testReportAfterExitShowsDatesAndKeepsRawSidecar: function () {
      const text = handler.fetchReportTimestamps(pid, upstreamDir);
      assertTrue(text.includes(dateLine), text);
      assertFalse(text.includes(rawLine), text);
      assertEqual(`${rawLine}\n`, fs.read(fs.join(rootDir, `sanitizer_reports.log.${pid}`)));
      assertEqual(`${rawLine}\n`, fs.read(fs.join(upstreamDir, `sanitizer_reports.log.${pid}`)));
    },

    testNoSidecarYieldsNoText: function () {
      assertEqual('', handler.fetchReportTimestamps(pid + 1, upstreamDir));
    },
  };
}

function sanHandlerProgressiveReadSuite() {
  const pid = 4711;
  let rootDir;

  function handlerFor(sanOptions) {
    let handler = new sanHandler('arangod', {isSan: true, sanOptions: sanOptions, isCov: false, covOptions: {}});
    handler.detectLogfiles(rootDir, rootDir);
    return handler;
  }

  return {
    setUp: function () {
      rootDir = fs.getTempFile('sanHandler', false);
      fs.makeDirectoryRecursive(rootDir);
    },

    tearDown: function () {
      fs.removeDirectoryRecursive(rootDir, true);
    },

    testPartialLineIsReadOnceComplete: function () {
      const handler = handlerFor({TSAN_OPTIONS: {}});
      const fn = fs.join(rootDir, `tsan.log.arangod.${pid}`);
      fs.write(fn, 'first\nsec');
      assertEqual({[fn]: ['first']}, handler.readNewReportLines(pid));
      fs.append(fn, 'ond\n');
      assertEqual({[fn]: ['second']}, handler.readNewReportLines(pid));
      assertNull(handler.readNewReportLines(pid));
    },

    // ASAN, LSAN and UBSAN share one log file
    testSharedAsanLogIsReadOnce: function () {
      const handler = handlerFor({ASAN_OPTIONS: {}, LSAN_OPTIONS: {}, UBSAN_OPTIONS: {}});
      const fn = fs.join(rootDir, `alubsan.log.arangod.${pid}`);
      fs.write(fn, 'report\n');
      assertEqual({[fn]: ['report']}, handler.readNewReportLines(pid));
    },
  };
}

jsunity.run(sanitizerReportTimestampSuite);
jsunity.run(sanHandlerTimestampSuite);
jsunity.run(sanHandlerProgressiveReadSuite);
return jsunity.done();
