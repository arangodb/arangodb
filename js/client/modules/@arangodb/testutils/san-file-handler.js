/* jshint strict: false, sub: true */
/* global print, arango */
'use strict';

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

const _ = require('lodash');
const fs = require('fs');
const path = require('path');
const crypto = require('@arangodb/crypto');
const crashUtils = require('@arangodb/testutils/crash-utils');
const tu = require('@arangodb/testutils/test-utils');
const {versionHas} = require("@arangodb/test-helper");
const internal = require('internal');

var regex = /[^\u0000-\u00ff]/; // Small performance gain from pre-compiling the regex
function containsDoubleByte(str) {
  if (!str.length) return false;
  if (str.charCodeAt(0) > 255) return true;
  return regex.test(str);
}

// Renders "<epoch µs>\t<summary>" as "<UTC ISO-8601 with µs>\t<summary>", the
// timestamp format of arangod's own log, so reports can be matched against it.
// Lines in any other format are returned unchanged.
function formatReportTimestampLine(line) {
  const match = /^(\d+)\t/.exec(line);
  if (match === null) {
    return line;
  }
  const micros = Number(match[1]);
  if (!Number.isSafeInteger(micros)) {
    // a digit run this long is no timestamp, and new Date() would throw
    // while a crash is being collected
    return line;
  }
  const millisIso = new Date(Math.floor(micros / 1000)).toISOString();
  const subMillis = String(micros % 1000).padStart(3, '0');
  return `${millisIso.slice(0, -1)}${subMillis}Z${line.slice(match[1].length)}`;
}

let foundReportFiles = new Set();
const coverage_name = 'LLVM_PROFILE_FILE';

class sanHandler {
  constructor(binaryName, options) {
    this.binaryName = binaryName;
    this.sanOptions = _.cloneDeep(options.sanOptions);
    this.covOptions = _.cloneDeep(options.covOptions);
    this.isCov = options.isCov;
    this.enabled = options.isSan;
    this.extremeVerbosity = options.extremeVerbosity;
    this.sanitizerLogPaths = {};
    this.reportLogPrefix = null;
    this.linesRead = {};
    this.backup = {};
  }
  detectLogfiles(rootDir, tmpDir) {
    this.tmpDir = tmpDir;
    if (this.enabled) {
      if (containsDoubleByte(rootDir)) {
        rootDir = tmpDir;
      }
      for (const [key, value] of Object.entries(this.sanOptions)) {
        // ASAN/LSAN/UBSAN cannot use different logfiles, so we need to use the same name for all
        let logName = key === "TSAN_OPTIONS" ? "tsan.log" : "alubsan.log";
        let oneLogFile = fs.join(rootDir, logName);
        // we need the log files to contain the exe name, otherwise our code to pick them up won't find them
        this.sanOptions[key]['log_exe_name'] = "true";
        const origPath = this.sanOptions[key]['log_path'];
        this.sanOptions[key]['log_path'] = oneLogFile;
        this.sanitizerLogPaths[key] = { upstream: origPath, local: oneLogFile };
      }
      // arangod's __sanitizer_report_error_summary override appends one
      // timestamped line per report to "<prefix>.<pid>", so reports can be
      // correlated with test cases. See arangod/RestServer/SanitizerReportHook.cpp.
      // rootDir is per instance, so servers cannot collide on a pid.
      this.reportLogPrefix = fs.join(rootDir, 'sanitizer_reports.log');
    }
  }
  getSanOptions() {
    let subProcesEnv = [`TMPDIR=${this.tmpDir}`];
    if (this.enabled) {
      for (const [key, value] of Object.entries(this.sanOptions)) {
        let oneSet = "";
        for (const [keyOne, valueOne] of Object.entries(value)) {
          if (oneSet.length > 0) {
            oneSet += ":";
          }
          let val = valueOne.replace(/,/g, '_');
          oneSet += `${keyOne}=${val}`;
        }
        subProcesEnv.push(`${key}=${oneSet}`);
      }
      if (this.reportLogPrefix !== null) {
        subProcesEnv.push(`ARANGODB_SANITIZER_REPORT_LOG=${this.reportLogPrefix}`);
      }
    }

    if (this.isCov) {
      let path = this.covOptions[coverage_name].split(fs.pathSeparator);
      if (path[path.length - 1] === "testingjs") {
        path.pop();
      }
      path.push(crypto.md5(String(internal.time() + Math.random())));
      subProcesEnv.push(`${coverage_name}=${fs.pathSeparator + fs.join(...path)}_${this.binaryName}`);
    }
    return subProcesEnv;
  }

  fetchSanFileAfterExit(pid) {
    if (!this.enabled) {
      return false;
    }
    let ret = false;
    let foundNewReport = false;
    for (const [key, value] of Object.entries(this.sanitizerLogPaths)) {
      const { upstream, local } = value;
      let fn = this.sanLogName(local, pid);
      if (foundReportFiles.has(fn)) {
        // we don't want to process the same file twice
        continue;
      }
      if (this.extremeVerbosity) {
        print(`checking for ${fn}: ${fs.exists(fn)}`);
      }
      if (fs.exists(fn)) {
        foundReportFiles.add(fn);
        foundNewReport = true;
        let content = fs.read(fn);
        if (upstream) {
          let outFn = this.sanLogName(upstream, pid);
          print("found file ", fn, " - writing file ", outFn);
          fs.write(outFn, content);
        }
        if (content.length > 10) {
          crashUtils.GDB_OUTPUT += `Report of '${this.binaryName}' in ${fn} contains: \n`;
          crashUtils.GDB_OUTPUT += content;
          ret = true;
        }
      }
    }
    // Only fetched alongside a newly found report: guards against
    // processing it twice, and keeps getNumSanitizerReports() counting
    // reports rather than sidecars.
    if (foundNewReport) {
      crashUtils.GDB_OUTPUT += this.fetchReportTimestamps(pid, this.upstreamDir());
    }
    return ret;
  }

  // the directory the sanitizer logs are published to, or null if none is configured
  upstreamDir() {
    for (const { upstream } of Object.values(this.sanitizerLogPaths)) {
      if (upstream) {
        return path.dirname(upstream);
      }
    }
    return null;
  }

  // Publishes the report timestamp sidecar of `pid` to `upstreamDir` and
  // returns it with dates, or '' if there is none.
  fetchReportTimestamps(pid, upstreamDir) {
    if (this.reportLogPrefix === null) {
      return '';
    }
    const fn = this.reportLogName(pid);
    if (!fs.exists(fn)) {
      // only arangod links the hook; other binaries never write this file
      return '';
    }
    const content = fs.read(fn);
    if (upstreamDir !== null) {
      fs.write(fs.join(upstreamDir, path.basename(fn)), content);
    }
    return `Sanitizer report timestamps (UTC) of '${this.binaryName}' in ${fn}: \n` +
      content.split('\n').map(formatReportTimestampLine).join('\n');
  }

  // Returns the complete lines appended to the sanitizer logs and the report
  // timestamp sidecar of process `pid` since the previous call, keyed by
  // file name, or null if there are none. A trailing line without newline is
  // left for the next call, as the sanitizer may still be writing it.
  readNewReportLines(pid) {
    if (!this.enabled) {
      return null;
    }
    // ASAN, LSAN and UBSAN share one log file, so the map names it three times
    let files = _.uniq(Object.values(this.sanitizerLogPaths).map(({local}) => local))
        .map(local => [this.sanLogName(local, pid), _.identity]);
    if (this.reportLogPrefix !== null) {
      files.push([this.reportLogName(pid), formatReportTimestampLine]);
    }
    let result = {};
    files.forEach(([fn, formatLine]) => {
      const lines = this.readNewLines(fn);
      if (lines.length > 0) {
        result[fn] = lines.map(formatLine);
      }
    });
    return _.isEmpty(result) ? null : result;
  }

  // assumes append-only files: lines of a file that shrank are silently skipped
  readNewLines(fn) {
    if (!fs.exists(fn)) {
      return [];
    }
    const complete = fs.read(fn).split('\n').slice(0, -1);
    const alreadyRead = this.linesRead[fn] || 0;
    this.linesRead[fn] = complete.length;
    return complete.slice(alreadyRead);
  }

  sanLogName(local, pid) {
    return `${local}.${this.binaryName}.${pid}`;
  }

  reportLogName(pid) {
    return `${this.reportLogPrefix}.${pid}`;
  }
}

// renders the result of instanceManager.getNewSanitizerReports()
function formatSanitizerReports(instanceReports) {
  return instanceReports.map(({instance, pid, reports}) => {
    let text = `\nSanitizer report of ${instance} (PID ${pid}):`;
    for (const [fileName, lines] of Object.entries(reports)) {
      text += `\n${fileName}:\n${lines.join('\n')}`;
    }
    return text;
  }).join('');
}

exports.sanHandler = sanHandler;
exports.formatSanitizerReports = formatSanitizerReports;
exports.formatReportTimestampLine = formatReportTimestampLine;
exports.getNumSanitizerReports = () => foundReportFiles.size;
exports.registerOptions = function(optionsDefaults, optionsDocumentation, optionHandlers) {
  const isCoverage = versionHas('coverage');
  const isSan = versionHas('asan') || versionHas('tsan');
  const isInstrumented = versionHas('asan') || versionHas('tsan') || versionHas('coverage');
  const haveFailAt = versionHas('failure-tests');
  const haveMaintainerMode = versionHas('maintainer-mode');
  tu.CopyIntoObject(optionsDefaults, {
    'isCov': isCoverage,
    'covOptions': {},
    'sanitizer': isSan,
    'isSan': isSan,
    'sanOptions': {},
    'isInstrumented': isInstrumented,
    'haveFailAt': haveFailAt, // silent option - automatically set only.
    'haveMaintainerMode': haveMaintainerMode, // silent option - automatically set only.
    'oneTestTimeout': (isInstrumented? 40 : 15) * 60,
    'httpTimeout': 240, // 4 minutes is enough!
  });

  tu.CopyIntoList(optionsDocumentation, [
    ' SUT instrumented binaries',
    '   - `sanitizer`: if set the programs are run with enabled sanitizer',
    '   - `isSan`: doubles oneTestTimeout value if set to true (for ASAN-related builds)',
    '     and need longer timeouts',
    '   - `isCov`: doubles oneTestTimeout value if set to true',
    ''
  ]);
  optionHandlers.push(function(options) {
    // fiddle in suppressions for sanitizers if not already set from an
    // outside script. this can populate the environment variables
    // - ASAN_OPTIONS
    // - UBSAN_OPTIONS
    // - LSAN_OPTIONS
    // - TSAN_OPTIONS
    // note: this code repeats existing logic that can be found in
    // scripts/unittest as well. according to @dothebart it must be
    // present in both code locations.
    if (options.isSan) {
      let sans = ['asan', 'lsan', 'ubsan'];
      if (versionHas('tsan')) {
        sans = ['tsan'];
      }
      sans.forEach(whichSan => {
        let fileName = whichSan + "_arangodb_suppressions.txt";
        let fullNameSup = `${fs.join(fs.makeAbsolute(''), fileName)}`;
        let sanOpt = `${whichSan.toUpperCase()}_OPTIONS`;
        options.sanOptions[sanOpt] = {};
        if (process.env.hasOwnProperty(sanOpt)) {
          let opt = process.env[sanOpt];
          delete process.env[sanOpt];
          opt.split(':').forEach(oneOpt => {
            let pair = oneOpt.split('=');
            if (pair.length === 2) {
              options.sanOptions[sanOpt][pair[0]] = pair[1];
            }
          });
          if (fs.exists(fileName)) {
            options.sanOptions[sanOpt]['suppressions'] = fullNameSup;
          }
        }
        else {
          options.sanOptions[sanOpt] = {};
        }
      });
    }
    print(options.sanOptions);
    if (options.isCov && process.env.hasOwnProperty(coverage_name)) {
      options.covOptions[coverage_name] = process.env[coverage_name];
      delete process.env[coverage_name];
    }
  });
};

