/* jshint strict: false, sub: true */
/* global print, arango, db */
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

const internal = require('internal');
const _ = require('lodash');
const tu = require('@arangodb/testutils/test-utils');
const pu = require('@arangodb/testutils/process-utils');
const fs = require('fs');
const { sanHandler } = require('@arangodb/testutils/san-file-handler');
const {
  sleep,
  killExternal,
  executeExternal,
  getExternalSpawned,
  SetGlobalExecutionDeadlineTo } = internal;
const { versionHas } = require("@arangodb/test-helper");
const isCov = versionHas('coverage');
const isSan = versionHas('tsan') || versionHas('aulsan');

/* Functions: */
const toArgv = internal.toArgv;

/* Constants: */
// const BLUE = internal.COLORS.COLOR_BLUE;
const CYAN = internal.COLORS.COLOR_CYAN;
const GREEN = internal.COLORS.COLOR_GREEN;
const RED = internal.COLORS.COLOR_RED;
const RESET = internal.COLORS.COLOR_RESET;
// const YELLOW = internal.COLORS.COLOR_YELLOW;

let logCounter = 0;

class ConfigBuilder {
  constructor (type) {
    this.config = {
      'log.foreground-tty': 'true'
    };
    this.type = type;
    switch (type) {
    case 'restore':
      this.configName = 'arangorestore.conf';
      this.binName = 'ARANGORESTORE_BIN';
      this.logprefix = 'restore';
      break;
    case 'dump':
      this.configName = 'arangodump.conf';
      this.binName = 'ARANGODUMP_BIN';
      this.logprefix = 'dump';
      break;
    case 'import':
      this.configName = 'arangoimport.conf';
      this.binName = 'ARANGOIMPORT_BIN';
      this.logprefix = 'import';
      break;
    default:
      throw new Error('Sorry this type of Arango-Binary is not yet implemented: ' + type);
    }
    this.config.configuration = fs.join(pu.CONFIG_DIR, this.configName);
  }

  setWhatToImport (what) {
    this.config['file'] = fs.join(pu.TOP_DIR, what.data);
    this.config['collection'] = what.coll;
    this.config['type'] = what.type;
    this.config['on-duplicate'] = what.onDuplicate || 'error';
    this.config['ignore-missing'] = what.ignoreMissing || false;
    if (what.headers !== undefined) {
      this.config['headers-file'] = fs.join(pu.TOP_DIR, what.headers);
    }

    if (what.skipLines !== undefined) {
      this.config['skip-lines'] = what.skipLines;
    }

    if (what.create !== undefined) {
      this.config['create-collection'] = what.create;
    }

    if (what.createDatabase !== undefined) {
      this.config['create-database'] = what.createDatabase;
    }

    if (what.database !== undefined) {
      this.config['server.database'] = what.database;
    }

    if (what.backslash !== undefined) {
      this.config['backslash-escape'] = what.backslash;
    }

    if (what.separator !== undefined) {
      this.config['separator'] = what.separator;
    }

    if (what.convert !== undefined) {
      this.config['convert'] = what.convert ? 'true' : 'false';
    }

    if (what.removeAttribute !== undefined) {
      this.config['remove-attribute'] = what.removeAttribute;
    }

    if (what.datatype !== undefined) {
      this.config['datatype'] = what.datatype;
    }

    if (what.mergeAttributes !== undefined) {
      this.config['merge-attributes'] = what.mergeAttributes;
    }

    if (what.batchSize !== undefined) {
      this.config['batch-size'] = what.batchSize;
    }

    if (what["from-collection-prefix"] !== undefined) {
      this.config["from-collection-prefix"] = what["from-collection-prefix"];
    }
    if (what["to-collection-prefix"] !== undefined) {
      this.config["to-collection-prefix"] = what["to-collection-prefix"];
    }
    if (what["overwrite-collection-prefix"] !== undefined) {
      this.config["overwrite-collection-prefix"] = what["overwrite-collection-prefix"];
    }
  }

  calculateLogFile() {
    this.config['log.file'] = fs.join(fs.getTempPath(), `${this.logprefix}_${logCounter}.log`);
    logCounter += 1;
  }

  getLogFile() {
    return fs.read(this.config['log.file']);
  }

  setDumpEnv() {
    this.config['dump-env'] = true;
  }
  setAuth(username, password) {
    if (username !== undefined) {
      this.config['server.username'] = username;
    }
    if (password !== undefined) {
      this.config['server.password'] = password;
    }
  }
  setEndpoint(endpoint) { this.config['server.endpoint'] = endpoint; }
  setDatabase(database) {
    if (this.haveSetAllDatabases()) {
      throw new Error("must not specify all-databases and database");
    }
    this.config['server.database'] = database;
  }
  setThreads(threads) {
    if (this.type !== 'restore' && this.type !== 'dump') {
      throw '"threads" is not supported for binary: ' + this.type;
    }
    this.config['threads'] = threads;
  }
  setIncludeSystem(active) {
    if (this.type !== 'restore' && this.type !== 'dump') {
      throw '"include-system-collections" is not supported for binary: ' + this.type;
    }
    this.config['include-system-collections'] = active ? 'true' : 'false';
  }
  setOutputDirectory(dir) {
    if (this.type !== 'dump') {
      throw '"output-directory" is not supported for binary: ' + this.type;
    }
    this.config['output-directory'] = fs.join(this.rootDir, dir);
  }
  getOutputDirectory() {
    return this.config['output-directory'];
  }
  setInputDirectory(dir, createDatabase) {
    if (this.type !== 'restore') {
      throw '"input-directory" is not supported for binary: ' + this.type;
    }
    this.config['input-directory'] = fs.join(this.rootDir, dir);
    if (createDatabase) {
      this.config['create-database'] = 'true';
    } else {
      this.config['create-database'] = 'false';
    }
  }
  setJwtFile(file) {
    delete this.config['server.password'];
    this.config['server.jwt-secret-keyfile'] = file;
  }
  hasJwt() {
    return this.config.hasOwnProperty('server.jwt-secret-keyfile');
  }
  setMaskings(dir) {
    if (this.type !== 'dump') {
      throw '"maskings" is not supported for binary: ' + this.type;
    }
    this.config['maskings'] = fs.join(pu.TOP_DIR, "tests/js/common/test-data/maskings", dir);
  }
  activateEncryption() { this.config['encryption.keyfile'] = fs.join(this.rootDir, 'secret-key'); }
  activateCompression() {
    if (this.type === 'dump') {
      this.config['--compress-output'] = true;
    }
  }
  activateVPack() {
    if (this.type === 'dump') {
      this.config['--dump-vpack'] = true;
    }
  }
  deactivateCompression() {
    if (this.type === 'dump') {
      this.config['--compress-output'] = false;
    }
  }
  setUseParallelDump(value = true) {
    if (this.type === 'dump') {
      this.config['parallel-dump'] = value;
    }
  }
  setUseSplitFiles(value = false) {
    if (this.type === 'dump') {
      this.config['split-files'] = value;
    }
  }
  setRootDir(dir) { this.rootDir = dir; }
  restrictToCollection(collection) {
    if (this.type !== 'restore' && this.type !== 'dump') {
      throw '"collection" is not supported for binary: ' + this.type;
    }
    this.config['collection'] = collection;
  }
  resetAllDatabases() {
    delete this.config['all-databases'];
  }
  setAllDatabases() {
    this.config['all-databases'] = 'true';
    delete this.config['server.database'];
  }
  haveSetAllDatabases() {
    return this.config.hasOwnProperty('all-databases');
  }
  activateFailurePoint() {
    if (this.type !== "restore") {
      throw '"activateFailurePoint" is not supported for binary: ' + this.type;
    }
    this.config['fail-after-update-continue-file'] = 'true';
  }
  enableContinue() {
    if (this.type !== "restore") {
      throw '"enableContinue" is not supported for binary: ' + this.type;
    }
    this.config['continue'] = 'true';
  }
  deactivateFailurePoint() {
    delete this.config['fail-after-update-continue-file'];
  }
  disableContinue() {
    delete this.config['continue'];
  }
  // the binary set may change between runs (--oldSource upgrade tests)
  toArgv() {
    this.config.configuration = fs.join(pu.CONFIG_DIR, this.configName);
    return internal.toArgv(this.config);
  }

  getExe() { return pu[this.binName]; }

  print() {
    print(this.getExe());
    print(this.config);
  }
}

const createBaseConfigBuilder = function (type, options, instanceInfo, database = '_system') {
  const cfg = new ConfigBuilder(type);
  if (options.extremeVerbosity) {
    cfg.setDumpEnv();
  }
  if (!options.jwtSecret) {
    cfg.setAuth(options.username, options.password);
  }
  if (options.hasOwnProperty('logForceDirect')) {
    cfg.config['log.force-direct'] = true;
  }
  if (options.hasOwnProperty('serverRequestTimeout')) {
    cfg.config['server.request-timeout'] = options.serverRequestTimeout;
  }
  cfg.setDatabase(database);
  cfg.setEndpoint(instanceInfo.endpoint);
  cfg.setRootDir(instanceInfo.rootDir);
  return cfg;
};

// //////////////////////////////////////////////////////////////////////////////
// //////////////////////////////////////////////////////////////////////////////
// / operate the arango commandline utilities
// //////////////////////////////////////////////////////////////////////////////
// //////////////////////////////////////////////////////////////////////////////

function makeArgsArangosh (options, instanceManager, force_jwt) {
  let args = {
    'configuration': fs.join(pu.CONFIG_DIR, 'arangosh.conf'),
    'javascript.startup-directory': pu.JS_DIR,
    'javascript.module-directory': pu.JS_ENTERPRISE_DIR,
    'flatCommands': ['--console.colors', 'false', '--quiet']
  };

  if (force_jwt) {
    args['server.jwt-token'] = instanceManager.JWT;
  } else {
    if (options.hasOwnProperty('username')) {
      args['server.username'] = options.username;
    }
    if (options.hasOwnProperty('password')) {
      args['server.password'] = options.password;
    }
  }
  if (options.forceNoCompress) {
    args['compress-transfer'] = false;
  }
  if (options.forceJson) {
    args['server.force-json'] = true;
  }
  if (options.extremeVerbosity) {
    args['log.level'] = ['warning', 'httpclient=debug', 'V8=debug'];
  }
  return args;
}

// //////////////////////////////////////////////////////////////////////////////
// / @brief runs arangosh
// //////////////////////////////////////////////////////////////////////////////

function runArangoshCmd (options, instanceInfo, addArgs, cmds, coreCheck = false) {
  let args = makeArgsArangosh(options);
  args['server.endpoint'] = instanceInfo.endpoint;

  if (addArgs !== undefined) {
    args = Object.assign(args, addArgs);
  }

  internal.env.INSTANCEINFO = JSON.stringify(instanceInfo.getStructure());
  const argv = toArgv(args).concat(cmds);
  return pu.executeAndWait(pu.ARANGOSH_BIN, argv, options, 'arangoshcmd', instanceInfo.rootDir, coreCheck);
}

function launchInShellBG  (file) {
  let IM = global.instanceManager;
  let args = makeArgsArangosh(IM.options);
  const logFile = `file://${file}.log`;
  let moreArgs = {
    'server.database': arango.getDatabaseName(),
    'server.request-timeout': IM.options.serverRequestTimeout,
    'log.foreground-tty': 'false',
    //'log.level': ['info', 'httpclient=debug', 'V8=debug'],
    'log.output': logFile,
    'javascript.execute': file,
    'server.endpoint': IM.endpoint,
  };
  _.assign(args, moreArgs);

  let sh = new sanHandler(pu.ARANGOSH_BIN.replace(/.*\//, ''), IM.options);
  sh.detectLogfiles(IM.rootDir, IM.rootDir);
  let env = sh.getSanOptions();
  env['INSTANCEINFO'] = JSON.stringify(IM.getStructure());
  const argv = toArgv(args);
  if (IM.options.extremeVerbosity) {
    print(argv);
  }
  let result = executeExternal(pu.ARANGOSH_BIN, argv, false, env);
  result.sh = sh;
  result['logFile'] = logFile;
  if (!result.hasOwnProperty('pid')) {
    throw new Error(`failed to launch arangosh with ${file} NO PID`);
  }
  let status = internal.statusExternal(result.pid);
  if (status.status !==  "RUNNING") {
    throw new Error(`failed to launch arangosh with ${file} and ${result.pid}`);
  }
  result.args = args;
  return result;
};

function launchPlainSnippetInBG (snippet, key) {
  let file = fs.getTempFile() + "-" + key;
  fs.write(file, snippet);
  return launchInShellBG(file);
}


function spawnStressArangoshInBG (arangoshList, snippet, key, volume, args) {
  let IM = global.instanceManager;
  let globalFn = fs.getTempFile();
  fs.write(globalFn, "x");
  let testFns = [];
  for (let i=0; i < volume; i++) {
    let testFn = fs.getTempFile() + `_${i}`;
    fs.write(testFn, "x");
    let mySnippet = `const fs = require('fs');
fs.remove('${testFn}');
let volume = ${volume};
let idx = ${i};
let endpoint = '${IM.endpoint}';
let passvoid = '${IM.options.password}';
while (fs.exists('${globalFn}')) {
   require('internal').sleep(0.1);
}
let args = ${JSON.stringify(args)};
let testfunc = ${String(snippet)};
testfunc();
`;
    arangoshList.push(
      launchPlainSnippetInBG(mySnippet, key + `_${i}`)
    );
  }
  // wait for the spawned clients to reach the entry gate:
  testFns.forEach(testFn => {
    while (fs.exists(testFn)) {
      sleep(0.1);
    }
  });
  // GO!
  fs.remove(globalFn);
  return true;
}

function launchSnippetInBG (options, snippet, key, cn, single=false) {
  let file = fs.getTempFile() + "-" + key;
  if (single) {
    fs.write(file, `
    (function() {
        function checkStop(noJitter){}
 ////////////////////////////////////////////////////////////////////////////////
       ${snippet}
////////////////////////////////////////////////////////////////////////////////
        db['${cn}'].insert({ _key: "${key}", done: true, iterations: 1, b: [{c: [{d: 'qwerty'}]}] });
    })();
    `);
  } else {
    fs.write(file, `
(function() {
  let tries = 0;
  function checkStop(noJitter) {
    tries += 1;
    if (${options.extremeVerbosity}) {
      console.info(\`checking \${tries} \${noJitter} => \${tries % 10 === 0 || noJitter}\`)
    }
    if (noJitter || tries % 10 === 0) {
     
      let ret = db['${cn}'].exists('stop');
      if (${options.extremeVerbosity}) {
       console.info(\`\${JSON.stringify(ret)} ret. \${ret !== false}\`)
      }
      return ret !== false;
    }
    if (${options.extremeVerbosity}) {
      console.info('continue')
    }
    return false;
  }
  try {
    while (true) {
      if (checkStop(false)) {
        console.info("exiting");
        break;
      }
////////////////////////////////////////////////////////////////////////////////
      function testCode() {
      ${snippet} ;
        return true;
      };
      if (!testCode()){
        break;
      }
////////////////////////////////////////////////////////////////////////////////
      if (${options.extremeVerbosity}) {
        console.info(\`.\${tries} - \${tries%10}\`);
      }
    }
  } catch (ex) {
     console.error(\`test has thrown: \${ex}\n\${ex.stack}\`);
     throw ex;
  }
  db['${cn}'].insert({ _key: "${key}", done: true, iterations: tries });
})();
    `);
  }
  let client = launchInShellBG(file);
  print(`${CYAN}started client with key '${key}', pid ${client.pid}, args: ${JSON.stringify(client.args)}${RESET}`);
  client.key = key;
  client.file = file;
  client.done = false;
  return client;
}

function readClientLogfile(client) {
  // remove file:// from the filename:
  let fn = client.logFile.slice(7);
  if (fs.exists(fn)) {
    return (`${Date()} test client with pid ${client.pid} has failed and wrote a logfile: \n${fs.readFileSync(fn).toString()}`);
  } else {
    return (`${Date()} test client with pid ${client.pid} has failed and did not write a logfile`);
  }
}


function joinBGShells (options, clients, waitFor, cn) {
  let IM = global.instanceManager;
  let tries = 0;
  let done = 0;
  let clientErrors = '';
  let haveErrors = false;

  while (++tries < waitFor) {
    clients.forEach(function (client) {
      if (!client.done) {
        client.status = internal.statusExternal(client.pid);
        if (client.status.status !== 'RUNNING') {
          let failed = client.sh.fetchSanFileAfterExit(client.pid);
          IM.serverCrashedLocal |= failed;
          client.failed = failed;
          client.done = true;
        }
        if (client.status.status === 'TERMINATED') {
          client.done = true;
          IM.serverCrashedLocal |= client.sh.fetchSanFileAfterExit(client.pid);
          client.failed = (client.status.exit !== 0);
          if (client.failed) {
            haveErrors = true;
            clientErrors = `${clientErrors}\n${readClientLogfile(client)}`;
          }
        }
      }
    });

    done = clients.reduce(function (accumulator, currentValue) {
      return accumulator + (currentValue.done ? 1 : 0);
    }, 0);

    if (done === clients.length) {
      break;
    }

    internal.sleep(0.5);
    if (options.extremeVerbosity && tries %10 === 0) {
      print(cn);
      print(db._collections());
      print(db[cn].toArray());
    }
  }

  let notAllJoined = done !== clients.length;
  if (notAllJoined || haveErrors) {
    IM.options.cleanup = false;
    if (notAllJoined) {
      // a client still running may wait for a hung request (BTS-2643);
      // save what the servers are waiting for while they still answer
      IM.dumpAsyncRegistries('not all shells could be joined');
    }
    let msg = '';
    if (notAllJoined) {
      msg += 'not all shells could be joined';
    }
    if (haveErrors) {
      msg += 'some shells exited with errors. Read on for their log output';
    }
    throw new Error(`${msg}:\n ${JSON.stringify(clients.filter(client => { return client.failed;}))}${clientErrors}`);
  }
}

function joinFinishedBGShells(options, clients) {
  let IM = global.instanceManager;
  let tries = 0;
  let done = clients.length;
  clients.forEach(function (client) {
    if (client.done) {
      done -= 1;
    } else {
      client.status = internal.statusExternal(client.pid);
      if (client.status.status !== 'RUNNING') { 
        let failed = client.sh.fetchSanFileAfterExit(client.pid);
        IM.serverCrashedLocal |= failed;
        client.failed = failed;
        client.done = true;
      }
      if (client.status.status === 'TERMINATED') {
        done -= 1;
        if (client.exit === 0) {
          IM.serverCrashedLocal |= client.sh.fetchSanFileAfterExit(client.pid);
          client.failed = false;
        } else {
          IM.options.cleanup = false;
          client.failed = true;
        }
      }
    }
  });
  return done;
}

function joinForceBGShells(options, clients) {
  let IM = global.instanceManager;
  let tries = 0;
  let done = clients.length;
  let success = true;
  clients.forEach(client => {
    client.status = internal.statusExternal(client.pid, false, 0.1);
    if (client.status.status === 'RUNNING') {
      client.status = internal.killExternal(client.pid, 9 /*SIG_KILL*/, false);
    } else if (client.status.status === 'TERMINATED' || client.status.status === 'NOT-FOUND') {
      client.done = true;
      IM.serverCrashedLocal |= client.sh.fetchSanFileAfterExit(client.pid);
      if (client.status.exit === 0) {
        client.failed = false;
      } else {
        success = false;
        IM.options.cleanup = false;
        client.failed = true;
        client.message = readClientLogfile(client);
      }
    }
  });
  internal.sleep(1);
  while (done > 0) {
    clients.forEach(client => {
      if (client.done) {
        done -= 1;
      } else {
        client.status = internal.statusExternal(client.pid);
        if (client.status.status === "STOPPED") {
          print('.');
        } else if (client.status.status !== 'RUNNING') {
          let failed = client.sh.fetchSanFileAfterExit(client.pid);
          IM.serverCrashedLocal |= failed;
          client.failed = failed;
          client.done = true;
        } else if (client.status.status === 'TERMINATED' || client.status.status === 'NOT-FOUND') {
          done -= 1;
          if (client.exit === 0) {
            IM.serverCrashedLocal |= client.sh.fetchSanFileAfterExit(client.pid);
            client.failed = false;
          } else {
            IM.options.cleanup = false;
            client.failed = true;
            success = false;
          }
        }
      }
    });
    internal.sleep(0.5);
  }
  return done === 0 && success;
}

function cleanupBGShells (clients, cn) {
  let IM = global.instanceManager;
  clients.forEach(function (client) {
    try {
      if (IM.options.cleanup) {
        fs.remove(client.file);
      }
    } catch (err) { }

    const logfile = client.file + '.log';
    if (client.failed) {
      print(`${RED}${readClientLogfile(client)}${RESET}`);
      if (fs.exists(logfile)) {
        print(`${RED}${Date()} test client with pid ${client.pid} has failed and wrote a logfile: \n${fs.readFileSync(logfile).toString()} ${RESET}`);
      } else {
        print(`${RED}${Date()} test client with pid ${client.pid} has failed and did not write a logfile${RESET}`);
      }
    } else {
      try {
        if (IM.options.cleanup) {
          fs.remove(logfile);
        }
      } catch (err) { }
    }
    if (!client.done) {
      // hard-kill all running instances
      try {
        let status = internal.statusExternal(client.pid).status;
        print(`${RED}${Date()} current not done client ${client.pid} status: ${status}${RESET}`);
        if (status === 'RUNNING') {
          print(`${RED}${Date()} forcefully killing test client with pid ${client.pid} ${db['${cn}'].exists('stop')}\n${JSON.stringify(db['${cn}'].toArray())}`);
          internal.killExternal(client.pid, 9 /*SIGKILL*/);
          client.status = internal.statusExternal(client.pid);
        }
      } catch (err) { }
    }
  });
}

function readRtaErrorLog(logFile) {
  let rx = new RegExp(/\\n/g);
  const unInteristingRtaLogTopics = [
    "9c2f7",
    "5095d",
    "2abe3",
    "930d9",
  ];
  const buf = fs.readBuffer(fs.join(logFile));
  let lineStart = 0;
  let maxBuffer = buf.length;
  let fnLines = "";
  for (let j = 0; j < maxBuffer; j++) {
    if (buf[j] === 10) { // \n
      let line = buf.utf8Slice(lineStart, j);
      lineStart = j + 1;

      let foundUninteresting = false;
      unInteristingRtaLogTopics.forEach(logToken => {
        if (line.search(logToken) !== -1) {
          foundUninteresting = true;
        }
      });
      if (!foundUninteresting) {
        // clip unnessecary noise from the start:
        if (line.search("8a210") > 0) {
          line = line.substring(line.search(': ') + 2);
        } else if (line.search("409ee") > 0 ||
                   line.search("cb0bd") > 0 ||
                   line.search("cb0bf") > 0) {
          line = line.substring(line.search('}') + 1);
        }
        fnLines += line.replace(rx, '\n') + '\n';
      }
    }
  }
  return fnLines;
}

// version that created the data; the SUT gets upgraded, the data does not
let rtaDataVersion;

function rtaMakedata(options, instanceManager, writeReadClean, msg, logFile, moreargv=[], addArgs=undefined) {
  if (rtaDataVersion === undefined) {
    if (pu.currentBinarySet !== 0) {
      throw new Error('rta oldVersion captured after the binary switch');
    }
    rtaDataVersion = internal.db._version();
  }
  let args = Object.assign(makeArgsArangosh(
    options, instanceManager,
    // waitData needs JWT access for the _users collection;
    // old arangosh (< 3.12.6) has no --server.jwt-token
    (writeReadClean === 2 && instanceManager.options.cluster &&
     !(options.oldSource !== undefined && pu.currentBinarySet === 0))
  ), {
    'server.endpoint': instanceManager.findEndpoint(),
    'server.connection-timeout': options.httpTimeout,
    'log.file': logFile,
    'log.level': ['warning', 'httpclient=debug', 'V8=debug'],
    'javascript.execute': [
      fs.join(options.rtasource, 'test_data', 'makedata.js'),
      fs.join(options.rtasource, 'test_data', 'checkdata.js'),
      fs.join(options.rtasource, 'test_data', 'waitdata.js'),
      fs.join(options.rtasource, 'test_data', 'cleardata.js')
    ][writeReadClean],
    'server.force-json': options.forceJson,
  });
  if (addArgs !== undefined) {
    args = Object.assign(args, addArgs);
  }
    
  let argv = toArgv(args);
  argv = argv.concat(['--', options.makedataDB],
                     moreargv, [
                       '--minReplicationFactor', '2',
                       '--progress', true,
                       '--printTimeTableMeasurement', true,
                       '--progress', 'true',
                       '--oldVersion', rtaDataVersion
                     ]);
  if (options.password) {
    argv = argv.concat(['--passvoid', options.password]);
  }
  if (options.rtaNegFilter !== '') {
    argv = argv.concat(['--skip', options.rtaNegFilter]);
  }
  if (options.forceOneShard) {
    argv = argv.concat(['--singleShard', 'true', '--createOneShardDatabase', 'true', '--countOffset', '1']);
  }
  if (options.hasOwnProperty('makedataArgs')) {
    argv = argv.concat(toArgv(options['makedataArgs']));
  }
  print(`\n${(new Date()).toISOString()}${GREEN}[============] Makedata : Trying ${args['javascript.execute']}\n ${msg} ... ${RESET}`);
  if (options.extremeVerbosity !== 'silence') {
    print(argv);
  }
  let ret;
  let timeout = (options.isInstrumented) ? 60 * 45 : 60 * 15;
  SetGlobalExecutionDeadlineTo(timeout);
  try {
    ret = pu.executeAndWait(pu.ARANGOSH_BIN, argv, options, 'arangosh', instanceManager.rootDir, options.coreCheck, timeout);
    timeout = SetGlobalExecutionDeadlineTo(0.0);
    if (timeout) {
      ret.status = false;
    }
  } catch (ex) {
    timeout = SetGlobalExecutionDeadlineTo(0.0);
    print(`${RED}${Date()}rtaMakedata(): caught exception during executing makedata: ${timeout?"timeout ":""}${ex}${RESET}`);
    ret = {
      status: false,
      message: `failed to execute ${argv} by: ${ex} ${ex.stack}`
    };
    let running = getExternalSpawned();
    running.forEach(process => {
      // [0] is not there in argv, only in arguments.
      if (process.arguments[0] === pu.ARANGOSH_BIN && (process.arguments.length -1) === argv.length) {
        print(`${RED}${Date()} rtaMakedata(): identified my process, killing ${JSON.stringify(process)}${RESET}`);
        let msg = killExternal(process.pid, 9);
        ret.message += '\n' + msg;
      }
    });
  }
  return ret;
}
function rtaWaitShardsInSync(options, instanceManager) {
  let args = Object.assign(makeArgsArangosh(options), {
    'server.endpoint': instanceManager.findEndpoint(),
    'log.file': fs.join(fs.getTempPath(), `rta_wait_for_shards_in_sync.log`),
    'log.level': ['warning', 'httpclient=debug', 'V8=debug'],
    'server.force-json': options.forceJson,
    'javascript.execute': fs.join(options.rtasource, 'test_data','run_in_arangosh.js'),
  });
  let myargs = toArgv(args).concat([
    '--javascript.module-directory',
    fs.join(options.rtasource, 'test_data'),
    '--',
    fs.join(options.rtasource, 'test_data', 'tests', 'js', 'server', 'cluster', 'wait_for_shards_in_sync.js'),
    '--args',
    'true'
  ]);
  if (options.extremeVerbosity !== 'silence') {
    print(myargs);
  }
  let rc = pu.executeAndWait(pu.ARANGOSH_BIN, myargs, options, 'arangosh', instanceManager.rootDir, options.coreCheck);
  return rc;
}
// //////////////////////////////////////////////////////////////////////////////
// / @brief runs arangoimport
// //////////////////////////////////////////////////////////////////////////////

function runArangoImportCfg (config, options, rootDir, coreCheck = false) {
  if (options.extremeVerbosity === true) {
    config.print();
  }
  return pu.executeAndWait(config.getExe(), config.toArgv(), options, pu.ARANGO_IMPORT_BIN, rootDir, coreCheck);
}

// //////////////////////////////////////////////////////////////////////////////
// / @brief runs arangodump or arangorestore based on config object
// //////////////////////////////////////////////////////////////////////////////

function runArangoDumpRestoreCfg (config, options, rootDir, coreCheck) {
  config.calculateLogFile();
  if (options.extremeVerbosity === true) {
    config.print();
  }

  let ret = pu.executeAndWait(config.getExe(), config.toArgv(), options, pu.ARANGORESTORE_BIN, rootDir, coreCheck);
  ret.message += `\nContents of log file ${config.config['log.file']}:\n` + config.getLogFile();
  return ret;
}

// //////////////////////////////////////////////////////////////////////////////
// / @brief runs arangodump or arangorestore
// //////////////////////////////////////////////////////////////////////////////

function runArangoDumpRestore (options, instanceInfo, which, database, rootDir, dumpDir = 'dump', includeSystem = true, coreCheck = false) {
  const cfg = createBaseConfigBuilder(which, options, instanceInfo, database);
  cfg.setIncludeSystem(includeSystem);
  if (rootDir) { cfg.setRootDir(rootDir); }

  if (which === 'dump') {
    cfg.setOutputDirectory(dumpDir);
  } else {
    cfg.setInputDirectory(dumpDir, true);
  }

  if (options.encrypted) {
    cfg.activateEncryption();
  }
  if (options.allDatabases) {
    cfg.setAllDatabases();
  }
  return runArangoDumpRestoreCfg(cfg, options, rootDir, coreCheck);
}

// //////////////////////////////////////////////////////////////////////////////
// / @brief runs arangobench
// //////////////////////////////////////////////////////////////////////////////

function runArangoBackup (options, instanceInfo, which, cmds, rootDir, coreCheck = false) {
  let args = {
    'configuration': fs.join(pu.CONFIG_DIR, 'arangobackup.conf'),
    'log.foreground-tty': 'true',
    'server.endpoint': instanceInfo.endpoint,
    'server.connection-timeout': 10 // 5s default
  };
  if (options.username) {
    args['server.username'] = options.username;
    args['server.password'] = "";
  }
  if (options.password) {
    args['server.password'] = options.password;
  }

  args = Object.assign(args, cmds);

  args['log.level'] = 'info';
  if (!args.hasOwnProperty('verbose')) {
    args['log.level'] = 'warning';
  }
  if (options.extremeVerbosity) {
    args['log.level'] = 'trace';
  }

  args['flatCommands'] = [which];

  return pu.executeAndWait(pu.ARANGOBACKUP_BIN, toArgv(args), options, 'arangobackup', instanceInfo.rootDir, coreCheck);
}

// //////////////////////////////////////////////////////////////////////////////
// / @brief runs arangobench
// //////////////////////////////////////////////////////////////////////////////

function runArangoBenchmark (options, instanceInfo, cmds, rootDir, coreCheck = false) {
  let args = {
    'configuration': fs.join(pu.CONFIG_DIR, 'arangobench.conf'),
    'log.foreground-tty': 'true',
    'server.username': options.username,
    'server.password': options.password,
    'server.endpoint': instanceInfo.endpoint,
    'server.connection-timeout': 10 // 5s default
  };

  args = Object.assign(args, cmds);

  if (!args.hasOwnProperty('verbose')) {
    args['log.level'] = 'warning';
    args['flatCommands'] = ['--quiet'];
  }

  return pu.executeAndWait(pu.ARANGOBENCH_BIN, toArgv(args), options, 'arangobench', instanceInfo.rootDir, coreCheck);
}

exports.makeArgs = {
  arangosh: makeArgsArangosh
};

exports.createBaseConfig = createBaseConfigBuilder;
exports.run = {
  arangoshCmd: runArangoshCmd,
  launchInShellBG: launchInShellBG,
  launchPlainSnippetInBG: launchPlainSnippetInBG,
  launchSnippetInBG: launchSnippetInBG,
  spawnStressArangoshInBG: spawnStressArangoshInBG,
  joinBGShells: joinBGShells,
  joinForceBGShells: joinForceBGShells,
  joinFinishedBGShells: joinFinishedBGShells,
  cleanupBGShells: cleanupBGShells,
  arangoImport: runArangoImportCfg,
  arangoDumpRestore: runArangoDumpRestore,
  arangoDumpRestoreWithConfig: runArangoDumpRestoreCfg,
  arangoBenchmark: runArangoBenchmark,
  arangoBackup: runArangoBackup,
  rtaWaitShardsInSync: rtaWaitShardsInSync,
  rtaMakedata: rtaMakedata,
  readRtaErrorLog: readRtaErrorLog
};

exports.registerOptions = function(optionsDefaults, optionsDocumentation) {
  tu.CopyIntoObject(optionsDefaults, {
    'rtasource': fs.makeAbsolute(fs.join('.', '3rdParty', 'rta-makedata')),
    'makedataArgs': undefined,
    'rtaRbacDir': undefined,
    'rtaNegFilter': '',
    'makedataDB': "_system",
    'serverRequestTimeout': (isCov || isSan) ? 30 * 40 : 120
  });

  tu.CopyIntoList(optionsDocumentation, [
    ' Client tools options:',
    '   - `serverRequestTimeout` The http timeout to arangods of any client tool',
    '   - `makedataDB`: Database to run makedata with, defaults to _system',
    '   - `rtasource`: source directory of rta-makedata if not 3rdparty.',
    '   - `rtaNegFilter`: inverse logic to --test.',
    '   - `makedataArgs`: list of arguments ala --makedataArgs:bigDoc true',
    '   - `rtaRbacDir`: directory holding the RBAC scenario runner (default: tests/api/rbac/rta). Used by rta_makedata when --rbac names a sidecar URL',
    ''
  ]);
};
