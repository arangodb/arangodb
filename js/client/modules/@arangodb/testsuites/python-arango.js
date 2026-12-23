/* jshint strict: false, sub: true */
/* global print, db */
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

const functionsDocumentation = {
  'python_driver': 'python_arango client driver test',
};
const optionsDocumentation = [
  '   - `pythonsource`: directory of the java driver',
  '   - `pythonOptions`: additional arguments to pass via the commandline',
];

const internal = require('internal');

const { SetGlobalExecutionDeadlineTo } = internal;

/* Modules: */
const _ = require('lodash');
const fs = require('fs');
const pu = require('@arangodb/testutils/process-utils');
const tu = require('@arangodb/testutils/test-utils');
const { runWithAllureReport } = require('@arangodb/testutils/testrunners');
const yaml = require('js-yaml');
const platform = require('internal').platform;
const time = require('internal').time;
const isEnterprise = require("@arangodb/test-helper").isEnterprise;

// const BLUE = require('internal').COLORS.COLOR_BLUE;
// const CYAN = require('internal').COLORS.COLOR_CYAN;
// const GREEN = require('internal').COLORS.COLOR_GREEN;
const RED = require('internal').COLORS.COLOR_RED;
const RESET = require('internal').COLORS.COLOR_RESET;
// const YELLOW = require('internal').COLORS.COLOR_YELLOW;

const testPaths = {
  'python_driver': []
};

// Run before the servers start: the driver's pyproject.toml against what the
// python-test image has. Its Python, its dependencies, and the development
// ones the image has or the tests import must be installed at versions they
// accept; other development tools (linters, docs) are only listed. Arguments:
// the driver checkout and the file to write what is missing to.
const checkDependencies = String.raw`
import sys
sys.path[:] = [p for p in sys.path if p]
try:
    import tomllib
except ModuleNotFoundError:
    print("Python before 3.11, python driver dependencies not checked")
    sys.exit(0)
import ast, pathlib, platform
from importlib import metadata
from packaging.requirements import Requirement
from packaging.specifiers import SpecifierSet
from packaging.utils import canonicalize_name

root, report = pathlib.Path(sys.argv[1]), sys.argv[2]
pyproject = root / "pyproject.toml"
if not pyproject.exists():
    print(f"{pyproject} missing, python driver dependencies not checked")
    sys.exit(0)
data = tomllib.loads(pyproject.read_text())
project = data.get("project", {})
reqs = [(r, "") for r in project.get("dependencies", [])]
for extra in ("dev", "test", "tests", "testing"):
    reqs += [(r, extra) for r in project.get("optional-dependencies", {}).get(extra, [])]
    reqs += [(r, extra) for r in data.get("dependency-groups", {}).get(extra, []) if isinstance(r, str)]

imported = set()
for path in (root / "tests").rglob("*.py"):
    try:
        tree = ast.parse(path.read_bytes())
    except (SyntaxError, ValueError):
        continue
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            imported.update(canonicalize_name(a.name.split(".")[0]) for a in node.names)
        elif isinstance(node, ast.ImportFrom) and node.module and not node.level:
            imported.add(canonicalize_name(node.module.split(".")[0]))

problems, unchecked, ok = [], [], 0
python = project.get("requires-python")
if python and not SpecifierSet(python).contains(platform.python_version(), prereleases=True):
    problems.append(f"Python {python}: {platform.python_version()} installed")
for text, extra in reqs:
    req = Requirement(text)
    if req.marker and not req.marker.evaluate({"extra": extra}):
        continue
    try:
        have = metadata.version(req.name)
    except metadata.PackageNotFoundError:
        if extra and canonicalize_name(req.name) not in imported:
            unchecked.append(req.name)
        else:
            problems.append(f"{text}: not installed")
        continue
    if not req.specifier.contains(have, prereleases=True):
        problems.append(f"{text}: {have} installed")
    else:
        ok += 1

pathlib.Path(report).write_text("".join(p + "\n" for p in problems))
for p in problems:
    print(f"python-test image lacks {p}")
if unchecked:
    print("not installed, not imported by the tests:", ", ".join(unchecked))
print(f"python driver dependencies: {ok} satisfied, {len(problems)} not")
sys.exit(1 if problems else 0)
`;

// //////////////////////////////////////////////////////////////////////////////
// / @brief TEST: shell_http
// //////////////////////////////////////////////////////////////////////////////

class runInPythonTest extends runWithAllureReport {
  constructor(options, testname, ...optionalArgs) {
    let opts = _.clone(options);
    let jwt_secret_folder = fs.join(fs.getTempPath(), "python_jwt_dir");
    fs.makeDirectoryRecursive(jwt_secret_folder);
    fs.write(fs.join(jwt_secret_folder, "first_jwt"), "watch my eyes Mogli watch my eye");
    fs.write(fs.join(jwt_secret_folder, "second_jwt"), "watch my eye watch my eyes Mogli");
    opts['password'] = 'pythonarango';
    opts['username'] = 'root';
    opts["encryptionAtRest"] = true;
    let serverOptions = {
      // needed by Python jwt tests, otherwise the returned token is "invalid", see RestAuthHandler.cpp:58
      'server.authentication': 'true',
      'server.jwt-secret-folder': jwt_secret_folder,
      // need by Python tests to query the options API
      'server.options-api': 'admin',
      'backup.api-enabled': true,
    };
    //opts['arangodConfig'] = 'arangod-auth.conf';
    _.defaults(opts, options);
    super(opts, testname, serverOptions, ...optionalArgs);
    this.info = "runInPythonTest";
    this.jwt_secret_folder = jwt_secret_folder;
  }
  checkSutCleannessBefore() {}
  checkSutCleannessAfter() { return true; }
  preStart() {
    const report = fs.join(fs.getTempPath(), 'python_driver_dependencies.txt');
    if (fs.exists(report)) {
      fs.remove(report);
    }
    const rc = internal.executeExternalAndWait(
      'python3', ['-c', checkDependencies, this.options.pythonsource, report]);
    if (rc.exit === 0) {
      return {state: true};
    }
    const lacks = fs.exists(report) && fs.read(report).trim() !== ''
          ? fs.read(report).trim().split('\n').join('; ')
          : 'see the dependency check output above';
    return {
      state: false,
      shutdown: true,
      message: ` The python-test image lacks what ${this.options.pythonsource} declares: ${lacks}. ` +
        'Update scripts/docker/python-test/requirements.in, lock it with ' +
        'scripts/docker/pip-lock.sh and rebuild the test images.'
    };
  }
  runOneTest(file) {
    print(this.instanceManager.setPassvoid(this.options.password));
    let testResultsDir = fs.join(this.instanceManager.rootDir, 'pythonresults');

    let args = [
      '--root', 'root',
      '--password', 'pythonarango',
      '--secret', this.instanceManager.jwt_secret,
      '--junitxml', 'test-results/junit.xml',
      '--log-cli-level', 'DEBUG',
      '--host', '127.0.0.1',
      '--port', `${this.instanceManager.endpointPort}`,
      '--alluredir', testResultsDir
    ];

    // The drivers default --foxx-path to /tests/static/service.zip, which only
    // exists inside their own docker containers, and use it both verbatim
    // (arangod reads it server-side) and '.'-prefixed relative to the checkout
    // (pytest uploads it), so overriding it with an absolute path would break
    // the upload subtests. Instead make the default resolvable by symlinking
    // /tests/static to the checkout; fall back to --foxx-path if that fails.
    const foxxStaticDir = fs.join(fs.normalize(fs.makeAbsolute(this.options.pythonsource)),
                                  'tests', 'static');
    if (fs.exists(fs.join(foxxStaticDir, 'service.zip')) &&
        !fs.exists(fs.join('/tests', 'static', 'service.zip'))) {
      try {
        if (!fs.isDirectory('/tests')) {
          fs.makeDirectory('/tests');
        }
        fs.linkFile(foxxStaticDir, fs.join('/tests', 'static'));
      } catch (ex) {
        print(RED + 'cannot provide /tests/static (' + ex + '), falling back to --foxx-path' + RESET);
        args.push('--foxx-path', fs.join(foxxStaticDir, 'service.zip'));
      }
    }

    let testSkipList = [];
    if (!this.options.cluster) {
      testSkipList.push('backup');
    }
    if (testSkipList.length > 0) {
      args = args.concat(['--skip'].concat(testSkipList));
    }
    if (this.options.cluster) {
      args = args.concat([
        '--cluster',
        '--port', `${this.instanceManager.endpointPorts[1]}`,
        '--port', `${this.instanceManager.endpointPorts[2]}`,
      ]);
    }
    if (this.options.testCase) {
      args = args.concat(['-k', this.options.testCase]);
    }
    if (this.options.pythonOptions !== '') {
      for (var key in this.options.pythonOptions) {
        args.push('--' + key + '=' + this.options.pythonOptions[key]);
      }
    }
    if (this.options.extremeVerbosity) {
      print(args);
    }
    let status = true;
    const cwd = fs.normalize(fs.makeAbsolute(this.options.pythonsource));
    SetGlobalExecutionDeadlineTo(this.options.oneTestTimeout);
    let results;
    try {
      const rc = pu.executeAndWait('pytest', args, this.options, "pythonDriver", cwd, false, this.options.oneTestTimeout, this.instanceManager, cwd);
      if (rc.exit !== 0) {
        status = false;
      }
      results = {
        message: '',
        status: status,
        failed: (status)?0:1,
      };
      SetGlobalExecutionDeadlineTo(0.0);
    } catch (ex) {
      status = false;
      let timeout = SetGlobalExecutionDeadlineTo(0.0);
      results = {
        timeout: timeout,
        status: false,
        failed: 1,
        message: `testrun has thrown ${ex.message} \n ${ex.stack}`
      };
    }
    this.getAllureResults(testResultsDir, results, status, "python-arango");
    return results;
  }
}

function pythonDriver (options) {
  let localOptions = Object.assign({}, options, tu.testServerAuthInfo);
  if (localOptions.cluster && localOptions.dbServers < 3) {
    localOptions.dbServers = 3;
    localOptions.coordinators = 3;
  }
  let rc = new runInPythonTest(localOptions, 'python_test').run([ 'python_test.js']);
  options.cleanup = options.cleanup && localOptions.cleanup;
  return rc;
}

exports.setup = function (testFns, opts, fnDocs, optionsDoc, allTestPaths) {
  Object.assign(allTestPaths, testPaths);
  testFns['python_driver'] = pythonDriver;
  tu.CopyIntoObject(fnDocs, functionsDocumentation);
  tu.CopyIntoList(optionsDoc, optionsDocumentation);
  tu.CopyIntoObject(opts, {
    'pythonOptions': '',
    'pythonsource': '../python-arango-async',
  });
};
