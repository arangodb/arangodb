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

/* Modules: */
const _ = require('lodash');
const internal = require('internal');
const fs = require('fs');
const yaml = require('js-yaml');
const arangosh = require('@arangodb/arangosh');
const pu = require('@arangodb/testutils/process-utils');
const tu = require('@arangodb/testutils/test-utils');
const rp = require('@arangodb/testutils/result-processing');
const inst = require('@arangodb/testutils/instance');
const pm = require('@arangodb/testutils/portmanager');
const { agencyMgr } = require('@arangodb/testutils/agency');
const crashUtils = require('@arangodb/testutils/crash-utils');
const {versionHas} = require("@arangodb/test-helper");
const AsciiTable = require('ascii-table');
const ArangoError = require('@arangodb').ArangoError;;
const netstat = require('node-netstat');
/* Functions: */
const {
  SetGlobalExecutionDeadlineTo,
  toArgv,
  executeExternal,
  executeExternalAndWait,
  killExternal,
  statusExternal,
  statisticsExternal,
  clusterHealth,
  base64Encode,
  testPort,
  download,
  errors,
  time,
  wait,
  sleep,
  db,
  platform } = internal;

/* Constants: */
// const BLUE = internal.COLORS.COLOR_BLUE;
const CYAN = internal.COLORS.COLOR_CYAN;
const GREEN = internal.COLORS.COLOR_GREEN;
const RED = internal.COLORS.COLOR_RED;
const RESET = internal.COLORS.COLOR_RESET;
// const YELLOW = internal.COLORS.COLOR_YELLOW;
const IS_A_TTY = internal.isATTy();

const termSignal = 15;

const instanceRole = inst.instanceRole;

let instanceCount = 1;
const seconds = x => x * 1000;



class instanceManager {
  constructor(protocol, options, addArgs, testname, tmpDir) {
    this.instanceCount = instanceCount++;
    this.protocol = protocol;
    this.options = options;
    this.addArgs = addArgs;
    this.tmpDir = tmpDir || fs.getTempPath();
    this.rootDir = fs.join(this.tmpDir, testname);
    process.env['ARANGOTEST_ROOT_DIR'] = this.rootDir;
    this.options.agency = this.options.agency || this.options.cluster;
    this.agencyMgr = new agencyMgr(options, this);
    this.instanceRoles = [];
    this.urls = [];
    this.endpoints = [];
    this.endpoint = undefined;
    this.endpointPorts = [];
    this.endpointPort = -1;
    this.connectedEndpoint = undefined;
    this.connectionHandle = undefined;
    this.privConnectionHandle = undefined;
    this.arangods = [];
    this.restKeyFile = '';
    this.tcpdump = null;
    this.dbName = "_System";
    this.userName = "root";
    this.memlayout = {};

    // be more sluggish with memory when running instrumented binaries
    if (this.options.isInstrumented && this.options.memory !== undefined) {
      this.options.memory *= 1.1;
    }
    this.cleanup = options.cleanup && options.server === undefined;
    if (!options.hasOwnProperty('startupMaxCount')) {
      this.startupMaxCount = 300;
    } else {
      this.startupMaxCount = options.startupMaxCount;
    }
    this.forceJWT = false;
    this.jwt_secret = "";
    this.JWT = "";
    this.handleJWT();
    this.expectAsserts = false;
    this.hasSetPassvoid = false;
    this.pm = pm.getPortManager(options);
    // Only when the built-in dummy will actually be launched (same condition as
    // launchInstance). findFreePort() probes ports, which throws under
    // --javascript.allow-port-testing false - see tests/js/client/permissions/ports.js.
    this.rbacPort = (this.options.rbac && typeof this.options.rbac !== "string")
          ? this.pm.findFreePort(this.options.minPort, this.options.maxPort)
          : null;
    this.rbacInstance = null;
  }

  handleJWT() {
    if (this.addArgs.hasOwnProperty('server.failure-point')) {
      // failurepoints may do fancy stuff. be sure to use the sys-auth JWT.
      this.forceJWT = true;
    }
    if (this.addArgs.hasOwnProperty('server.jwt-secret')) {
      this.jwt_secret = this.addArgs['server.jwt-secret'];
    } else if (this.options.hasOwnProperty('jwtSecret')) {
      this.jwt_secret = this.options.jwtSecret;
      this.addArgs['server.jwt-secret'] = this.jwt_secret;
    }
    if (this.addArgs.hasOwnProperty('server.jwt-secret-folder')) {
      this.options.jwtFiles = fs.list(this.addArgs['server.jwt-secret-folder']);
      this.options.jwtFiles = this.options.jwtFiles.sort();
      this.jwt_secret = inst.loadJWTKeyFile(fs.join(this.addArgs['server.jwt-secret-folder'],
                                                    this.options.jwtFiles[0]));
    } else if (this.addArgs.hasOwnProperty('server.jwt-secret-keyfile')) {
      this.restKeyFile = this.addArgs['server.jwt-secret-keyfile'];
      this.jwt_secret = inst.loadJWTKeyFile(this.restKeyFile);
    } else if (this.options.cluster && (this.jwt_secret === "") &&
               !this.addArgs.hasOwnProperty('server.jwt-secret')) {
      this.jwt_secret = "Open Sesame!Open Sesame!Open Ses";
      this.addArgs['server.jwt-secret'] = this.jwt_secret;
    }

    if (this.options.encryptionAtRest) {
      if (this.addArgs.hasOwnProperty('rocksdb.encryption-keyfile')) {
        this.restKeyFile = this.addArgs['rocksdb.encryption-keyfile'];
      } else if (this.addArgs.hasOwnProperty('rocksdb.encryption-keyfolder')) {
        this.restKeyFile = fs.join(this.rootDir, fs.list(this.addArgs['rocksdb.encryption-keyfolder'])[0]);
      } else {
        fs.makeDirectoryRecursive(this.rootDir);
        this.restKeyFile = fs.join(this.rootDir, 'openDiskSesame.txt');
        fs.write(this.restKeyFile, "Open Sesame!Disk Sesame!Open Ses");
        this.addArgs['rocksdb.encryption-keyfile'] = this.restKeyFile;
      }
    }
    this.agencyMgr.jwt_secret = this.jwt_secret;
    this.JWT = inst.encodeJWTSecret(this.jwt_secret);
  }

  disconnect() {
    if (this.connectionHandle) {
      arango.disconnectHandle(this.connectionHandle);
    }
    if (this.privConnectionHandle) {
      arango.disconnectHandle(this.privConnectionHandle);
    }
    this.arangods.forEach(arangod => {
      arangod._disconnect();
    });
    if (this.options.extremeVerbosity) {
      this.arangods[0].dumpConnectionTable(true);
    }
  }
  destructor(cleanup) {
    this.disconnect();
    this.arangods.forEach(arangod => {
      arangod.pm.deregister(arangod.port);
      if (arangod.serverCrashedLocal) {
        cleanup = false;
      }
    });
    this.stopTcpDump();
    if (this.cleanup && cleanup) {
      this._cleanup();
    }
    arango.flushConnectionCache();
    this.arangods = [];
  }
  getStructure() {
    let d = [];
    let ln = "";
    if (this.agencyMgr.leader !== null) {
      ln = this.agencyMgr.leader.name;
    }
    this.arangods.forEach(arangod => { d.push(arangod.getStructure());});
    return {
      protocol: this.protocol,
      options: this.options,
      addArgs: this.addArgs,
      rootDir: this.rootDir,
      leader: ln,
      agencyConfig: this.agencyMgr.getStructure(),
      urls: this.urls,
      url: this.url,
      endpoints: this.endpoints,
      endpoint: this.endpoint,
      endpointPorts: this.endpointPorts,
      endpointPort: this.endpointPort,
      arangods: d,
      restKeyFile: this.restKeyFile,
      jwt_secret: this.jwt_secret,
      tcpdump: this.tcpdump,
      cleanup: this.cleanup,
      rbacPort: this.rbacPort,
    };
  }
  setFromStructure(struct) {
    this.arangods = [];
    this.agencyMgr.setFromStructure(struct['agencyConfig']);
    this.protocol = struct['protocol'];
    this.options = struct['options'];
    this.options['dummy'] = true;
    this.addArgs = struct['addArgs'];
    this.rootDir = struct['rootDir'];
    this.urls = struct['urls'];
    this.url = struct['url'];
    this.endpoints = struct['endpoints'];
    this.endpoint = struct['endpoint'];
    this.endpointPorts = struct['endpointPorts'];
    this.endpointPort = struct['endpointPort'];
    this.restKeyFile = struct['restKeyFile'];
    this.jwt_secret = struct['jwt_secret'];
    this.tcpdump = struct['tcpdump'];
    this.cleanup = struct['cleanup'];
    this.rbacPort = struct['rbacPort'];
    struct['arangods'].forEach(arangodStruct => {
      let oneArangod = new inst.instance(this.options, '', 'tcp',
                                         this.agencyMgr, {},
                                         this.tmpDir, this.tmpDir,
                                         this.jwt_secret, 0, this.rbacPort);
      oneArangod.setFromStructure(arangodStruct);
      this.arangods.push(oneArangod);
      if (oneArangod.isAgent()) {
        this.agencyMgr.agencyInstances.push(oneArangod);
      }
    });
    let ln = struct['leader'];
    if (ln !== "") {
      this.arangods.forEach(arangod => {
        if (arangod.name === ln) {
          this.agencyMgr.leader = arangod;
        }
      });
    }
    this.arangods.forEach(arangod => {
      if (this.endpoint === arangod.endpoint) {
        arangod.setThisConnectionHandle();
        this.endpointPort = arangod.port;
      }
    });
  }
  // Initializes an instanceManager from deployment info provided by an
  // external test runner (e.g., Toast) that already manages the server
  // lifecycle. The struct must contain:
  //   { protocol, endpoint, url, rootDir,
  //     arangods: [{ id, instanceRole, endpoint, url, port }] }
  static fromDeploymentInfo(struct) {
    let protocol = struct.protocol || 'tcp';
    let mgr = new instanceManager(protocol, {dummy: true}, {}, '', struct.rootDir || fs.getTempPath());
    mgr.rootDir = struct.rootDir || mgr.rootDir;
    mgr.endpoint = struct.endpoint;
    mgr.url = struct.url;
    mgr.endpoints = [];
    mgr.urls = [];

    (struct.arangods || []).forEach(srv => {
      let rootDir = srv.rootDir || '';
      let arangod = new inst.instance(mgr.options, srv.instanceRole, protocol,
                                      mgr.agencyMgr, {},
                                      rootDir, mgr.tmpDir, '',
                                      '', 0);
      arangod.id = srv.id;
      arangod.instanceRole = srv.instanceRole;
      arangod.endpoint = srv.endpoint;
      arangod.url = srv.url;
      arangod.port = srv.port;
      arangod.name = srv.instanceRole + ' - ' + srv.port;
      arangod.upAndRunning = true;
      mgr.arangods.push(arangod);
      mgr.endpoints.push(srv.endpoint);
      mgr.urls.push(srv.url);
    });

    return mgr;
  }
  dumpSUT(moreText) {
    const tableColumnHeaders = [
        "role", "port", "pid", "serverID", "handle", "data directory"
    ];
    let resultTable = new AsciiTable("");
    resultTable.setHeading(tableColumnHeaders);
    this.arangods.forEach(arangod => {
      resultTable.addRow([
        arangod.instanceRole,
        arangod.port,
        arangod.pid,
        arangod.id,
        arangod.connectionHandle,
        arangod.dataDir
      ]);
    });
    print(CYAN + resultTable.toString() + RESET);
    this.arangods[0].dumpConnectionTable(true);
    this.gatherNetstat();
    this.printNetstat();
    print(CYAN + moreText + RESET);
  }
  setPassvoid() {
    if (!arango.isConnected()) {
      throw new Error('connecting the database failed');
    }
    try {
      this.hasSetPassvoid = true;
      this.arangods.forEach(arangod => { arangod.hasSetPassvoid = true; });
      return require('org/arangodb/users').save(this.options.username, this.options.password);
    } catch (ex) {
      if (ex.errorNum === errors.ERROR_USER_DUPLICATE.code) {
        this.hasSetPassvoid = true;
        return require('org/arangodb/users').update(this.options.username, this.options.password);
      }
      throw ex;
    }
  }
  getInstanceByID(urlIDOrShortName) {
    let ret = this.arangods.filter(arangod => arangod.matches(undefined, urlIDOrShortName));
    if (ret.length !== 1) {
      throw new Error(`wasn't able to determinde ${urlIDOrShortName} ${ret}`);
    }
    return ret[0];
  }
  getInstancesRole(role) {
    let ret = this.arangods.filter(arangod => arangod.matches(role));
    if (ret.length === 0) {
      throw new Error(`wasn't able to find any instance of kind ${role}`);
    }
    return ret;
  }
  getTypeToUrlsMap() {
    let ret = new Map();
    this.instanceRoles.forEach(role => {
      ret.set(role, []);
    });
    this.arangods.forEach(arangod => {
      ret.get(arangod.instanceRole).push(arangod.url);
    });
    return ret;
  }
  rememberConnection(privileged) {
    if (privileged) {
      this.privConnectionHandle = arango.getConnectionHandle();
      return;
    }
    this.connectionHandle = arango.getConnectionHandle();
    this.dbName = '_system';
    try {
      this.dbName = db._name();
    } catch (e) {}
    this.userName = arango.connectedUser();
    this.connectedEndpoint = arango.getEndpoint();
    db._useDatabase('_system');
  }
  reconnectMe(privileged) {
    if (privileged) {
      if (this.privConnectionHandle !== undefined) {
        try {
          let ret = arango.connectHandle(this.privConnectionHandle);
          db._useDatabase(this.dbName);
          return ret;
        } catch (ex) {
          print(`${RED}${Date()} failed to reconnect handle ${this.privConnectionHandle} ${ex} - trying conventional reconnect.${RESET}`);
        }
      }
      return this.reconnect(true);
    } else {
      if (this.connectionHandle !== undefined) {
        try {
          let ret = arango.connectHandle(this.connectionHandle);
          db._useDatabase(this.dbName);
          return ret;
        } catch (ex) {
          print(`${RED}${Date()} failed to reconnect handle ${this.connectionHandle} ${ex} - trying conventional reconnect.${RESET}`);
        }
      }
      let ret =  arango.reconnect(this.connectedEndpoint, this.dbName, this.userName, this.options.password);
      this.connectionHandle = arango.getConnectionHandle();
      return ret;
    }
  }
  debugCanUseFailAt() {
    const res = arango.GET_RAW("_admin/debug/failat");
    if (res.code !== 200) {
      if (res.code === 401) {
        throw `Error asking for failure point.`;
      }
      return false;
    }
    return res.parsedBody === true;
  }
  debugSetFailAtNonAgency(failurePoint) {
    let count = 0;
    this.arangods.forEach(arangod => {
      if (!arangod.isAgent()) {
        if (arangod.debugSetFailAt(failurePoint)) {
          count += 1;
        }
      }
    });
    if (count === 0) {
      let msg = "";
      this.arangods.forEach(arangod => {msg += `\n Name => ${arangod.name}  ShortName => ${arangod.shortName} Role=> ${arangod.instanceRole} URL => ${arangod.url} Endpoint: => ${arangod.endpoint}`;});
      throw new Error(`no server matched your conditions to set failurepoint ${failurePoint},${msg}`);
    }
  }
  
  debugSetFailAt(failurePoint, role, urlIDOrShortName) {
    let count = 0;
    this.arangods.forEach(arangod => {
      if (!arangod.matches(role, urlIDOrShortName)) {
        return;
      }
      if (arangod.debugSetFailAt(failurePoint)) {
        count += 1;
      }
    });
    if (count === 0) {
      let msg = "";
      this.arangods.forEach(arangod => {msg += `\n Name => ${arangod.name}  ShortName => ${arangod.shortName} Role=> ${arangod.instanceRole} URL => ${arangod.url} Endpoint: => ${arangod.endpoint}`;});
      throw new Error(`no server matched your conditions to set failurepoint ${failurePoint}, ${urlIDOrShortName}, ${role},${msg}`);
    }
  }
  debugShouldFailAt(failurePoint, role, urlIDOrShortName) {
    let count = 0;
    this.arangods.forEach(arangod => {
      if (!arangod.matches(role, urlIDOrShortName)) {
        return;
      }
      if (arangod.debugShouldFailAt(failurePoint)) {
        count += 1;
      }
    });
    if (count === 0) {
      let msg = "";
      this.arangods.forEach(arangod => {msg += `\n Name => ${arangod.name}  ShortName => ${arangod.shortName} Role=> ${arangod.instanceRole} URL => ${arangod.url} Endpoint: => ${arangod.endpoint}`;});
      throw new Error(`no server matched your conditions to set failurepoint ${failurePoint}, ${urlIDOrShortName}, ${role},${msg}`);
    }
  }
  debugResetRaceControl(role, urlIDOrShortName) {
    this.arangods.forEach(arangod => {
      if (!arangod.matches(role, urlIDOrShortName)) {
        return;
      }
      arangod.debugResetRaceControl();
    });
  }
  debugRemoveFailAt(failurePoint, role, urlIDOrShortName) {
    this.arangods.forEach(arangod => {
      if (!arangod.matches(role, urlIDOrShortName)) {
        return;
      }
      arangod.debugClearFailAt(failurePoint);
    });
  }
  debugClearFailAt(failurePoint, role, urlIDOrShortName) {
    this.arangods.forEach(arangod => {
      if (!arangod.matches(role, urlIDOrShortName)) {
        return;
      }
      arangod.debugClearFailAt(failurePoint);
    });
  }
  debugTerminate(msg, signal_to_expect) {
    try {
      this.arangods.forEach(arangod => {
        arangod.debugTerminate(msg, signal_to_expect);
      });
    } catch (ex) {
      this.shutdownInstance(true, "debug terminate failed");
      throw ex;
    }
    return 0;
  }
  checkDebugTerminated() {
    let ret = true;
    this.arangods.forEach(arangod => {ret = arangod.checkDebugTerminated() && ret;});
    return ret;
  }

  _getNames(arangods) {
    let names = [];
    arangods.forEach(arangod => {names.push(arangod.name);});
    return names;
  }

  _cleanup() {
    this.arangods.forEach(instance => { instance.cleanup(); });
    if (this.options.extremeVerbosity) {
      print(CYAN + "cleaning up manager's Directory: " + this.rootDir + RESET);
    }
    fs.removeDirectoryRecursive(this.rootDir, true);
  }

  _getMemLayout () {
    if (this.options.memory !== undefined) {
      if (this.options.cluster) {
        // Distribute 8 % agency, 23% coordinator, 69% dbservers
        this.memlayout[instanceRole.agent] = Math.round(this.options.memory * (8/100) / this.options.agencySize);
        this.memlayout[instanceRole.dbServer] = Math.round(this.options.memory * (69/100) / this.options.dbServers);
        this.memlayout[instanceRole.coordinator] = Math.round(this.options.memory * (23/100) / this.options.coordinators);
      } else if (this.options.agency) {
        this.memlayout[instanceRole.agent] = Math.round(this.options.memory / this.options.agencySize);
      } else {
        this.memlayout[instanceRole.single] = Math.round(this.options.memory / this.options.singles);
      }
    } else {
      // no memory limits
      if (this.options.cluster) {
        this.memlayout[instanceRole.agent] = 0;
        this.memlayout[instanceRole.dbServer] = 0;
        this.memlayout[instanceRole.coordinator] = 0;
      } else if (this.options.agency) {
        this.memlayout[instanceRole.agent] = 0;
      } else {
        this.memlayout[instanceRole.single] = 0;
      }
    }
  }

  prepareInstance () {
    try {
      let frontendCount = 0;
      if (this.options.hasOwnProperty('server')) {
        /// external server, not managed by us.
        this.endpoint = this.options.server;
        this.rootDir = this.options.serverRoot;
        this.url = this.options.server.replace('tcp', 'http');
        arango.reconnect(this.endpoint, '_system', 'root', '');
        return true;
      }
      this._getMemLayout();
      if (this.options.agency) {
        for (let count = 0;
             count < this.agencyMgr.agencySize;
             count ++) {
          this.arangods.push(new inst.instance(
            this.options, instanceRole.agent, this.protocol,
            this.agencyMgr, this.addArgs,
            fs.join(this.rootDir, instanceRole.agent + "_" + count), this.tmpDir,
            this.jwt_secret, this.memlayout[instanceRole.agent], this.rbacPort));
        }
        this.instanceRoles.push(instanceRole.agent);
      }

      if (this.options.cluster) {
        for (let count = 0;
             count < this.options.dbServers;
             count ++) {
          this.arangods.push(new inst.instance(
            this.options, instanceRole.dbServer, this.protocol,
            this.agencyMgr, this.addArgs,
            fs.join(this.rootDir, instanceRole.dbServer + "_" + count), this.tmpDir,
            this.jwt_secret, this.memlayout[instanceRole.dbServer], this.rbacPort));
        }
        this.instanceRoles.push(instanceRole.dbServer);

        for (let count = 0;
             count < this.options.coordinators;
             count ++) {
          this.arangods.push(new inst.instance(
            this.options, instanceRole.coordinator, this.protocol,
            this.agencyMgr, this.addArgs,
            fs.join(this.rootDir, instanceRole.coordinator + "_" + count), this.tmpDir,
            this.jwt_secret, this.memlayout[instanceRole.coordinator], this.rbacPort));
          frontendCount ++;
        }
        this.instanceRoles.push(instanceRole.coordinator);
      }  else {
        for (let count = 0;
             !this.options.agency && count < this.options.singles;
             count ++) {
          // Single server...
          this.arangods.push(new inst.instance(
            this.options, instanceRole.single, this.protocol,
            this.agencyMgr, this.addArgs,
            fs.join(this.rootDir, instanceRole.single + "_" + count), this.tmpDir,
            this.jwt_secret, this.memlayout[instanceRole.single], this.rbacPort));
          this.urls.push(this.arangods[this.arangods.length -1].url);
          this.endpoints.push(this.arangods[this.arangods.length -1].endpoint);
          this.endpointPorts.push(this.arangods[this.arangods.length -1].port);
          frontendCount ++;
        }
        this.instanceRoles.push(instanceRole.single);
      }
      if (frontendCount > 0) {
        this.url = this.urls[0];
        this.endpoint = this.endpoints[0];
        this.endpointPort = this.endpointPorts[0];
      } else {
        this.url = null;
        this.endpoint = null;
        this.endpointPort = -1;
      };
      if (this.arangods[0].args.hasOwnProperty('database.password') &&
          (this.arangods[0].args['database.password'] !== undefined)) {
        this.hasSetPassvoid = true;
        this.options.password = this.arangods[0].args['database.password'];
      }
    } catch (e) {
      print(e, e.stack);
      return false;
    }
  }

  launchInstance() {
    if (this.options.hasOwnProperty('server')) {
      print("external server configured - not testing readyness! " + this.options.server);
      return;
    }
    if (this.options.rbac && typeof this.options.rbac !== "string") {
      if (this.options.extremeVerbosity) {
        print(`Launching RBAC dummy [
          '--port', '${this.rbacPort}',
          '--jwtstr', ${this.JWT},]`
        );
      }
      this.rbacInstance = executeExternal('utils/rbac_dummy.py', [
        '--port', `${this.rbacPort}`,
        '--jwtstr', this.JWT,
      ]);
    }
    const startTime = time();
    try {
      let count = 0;
      this.arangods.forEach(arangod => {
        arangod.startArango(JSON.stringify(this.getStructure()));
        count += 1;
        this.agencyMgr.detectAgencyAlive(false);
      });
      if (this.options.cluster) {
        this.checkClusterAlive();
      }
      this.launchFinalize(startTime);
      return true;
    } catch (e) {
      // disable watchdog
      let hasTimedOut = SetGlobalExecutionDeadlineTo(0.0);
      if (hasTimedOut) {
        print(RED + Date() + ' Deadline reached! Forcefully shutting down!' + RESET);
      } else {
        print(`${RED}${Date()} Startup failed! Forcefully shutting down:\n${e.message}${e.stack}\n${RESET}`);
      }
      this._stopAliveMonitoring();
      this.arangods.forEach(arangod => {
        try {
          arangod.shutdownArangod(true);
        } catch(e) {
          print("Error cleaning up: ", e, e.stack);
        }
      });
      print(e, e.stack);
      return false;
    }
  }

  // Each monitored arangod that dies re-arms the global deadline, which makes
  // the cleanup of all remaining instances throw. Stop watching all of them
  // first; retry if one dies while we are doing so.
  _stopAliveMonitoring() {
    if (!this.options.enableAliveMonitor) {
      return;
    }
    while (true) {
      SetGlobalExecutionDeadlineTo(0.0);
      try {
        this.arangods
          .filter(arangod => arangod.pid !== null)
          .forEach(arangod => internal.removePidFromMonitor(arangod.pid));
        return;
      } catch (e) {
        if (!(e instanceof ArangoError && e.errorNum === errors.ERROR_DISABLED.code)) {
          throw e;
        }
      }
    }
  }

  restartOneInstance(moreArgs, startTime) {
    /// todo
    if (this.options.cluster && !this.options.skipReconnect) {
      this.checkClusterAlive({}); // todo addArgs
      this.reconnect(false);
    }
    this.launchFinalize(startTime);
  }


  // //////////////////////////////////////////////////////////////////////////////
  // / @brief scans the log files for important infos
  // //////////////////////////////////////////////////////////////////////////////
  nonfatalAssertSearch() {
    this.expectAsserts = true;
  }
  readImportantLogLines (logPath) {
    return this._collectLogLines(arangod => arangod.readImportantLogLines([]));
  }
  readFatalLogLines () {
    return this._collectLogLines(arangod => arangod.readFatalLogLines());
  }
  _collectLogLines (readLines) {
    let linesByInstance = {};
    this.arangods.forEach(arangod => {
      let lines = readLines(arangod);
      if (lines.length > 0) {
        linesByInstance[arangod.name] = lines;
      }
    });
    return linesByInstance;
  }

  // //////////////////////////////////////////////////////////////////////////////
  // //////////////////////////////////////////////////////////////////////////////
  // / Server up/down utilities
  // //////////////////////////////////////////////////////////////////////////////
  // //////////////////////////////////////////////////////////////////////////////


  // //////////////////////////////////////////////////////////////////////////////
  // / @brief waits for garbage collection using /_admin/execute
  // //////////////////////////////////////////////////////////////////////////////

  waitOnServerForGC (instanceInfo, options, waitTime) {
    if (this.options.skipServerJS) {
      return {
        status: true,
        message: "skipped for servers without javascript"
      };
    }
    let baseUrl = this.url;
    if (instanceInfo !== undefined) {
      baseUrl = instanceInfo.url;
    }
    try {
      print(Date() + ' waiting ' + waitTime + ' for server GC');
      // TODO requestOptions.timeout = waitTime * 10;

      let reply = arango.POST_RAW('/_admin/execute?returnAsJSON=true',
                                  'require("internal").wait(' + waitTime + ', true);');
      print(Date() + ' waiting ' + waitTime + ' for server GC - done.');

      if (!reply.error && reply.code === 200) {
        return JSON.parse(reply.body);
      } else {
        return {
          status: false,
          message: yaml.safeDump(reply.body)
        };
      }
    } catch (ex) {
      return {
        status: false,
        message: ex.message || String(ex),
        stack: ex.stack
      };
    }
  }

  waitForAgencyJob(jobId, timeout, jobMessage, expectState='Finished') {
    let count = 0;
    let jobStatus;

    while (true) {
      if (count > timeout) {
        throw new Error(`FAILED to ${jobMessage} after TIMEOUT ${timeout} - ${JSON.stringify(jobStatus)}`);
      }
      sleep(0.1);
      jobStatus = arango.GET_RAW('/_admin/cluster/queryAgencyJob?id=' + jobId);
      if (jobStatus.parsedBody.status === 'Failed' && expectState !== 'Failed') {
        let msg = `FAILED ${jobMessage} - ${JSON.stringify(jobStatus)}`;
        print(`${RED}${Date()} ${msg} ${JSON.stringify(jobStatus)}${RESET}`);
        return false;
      }
      if (jobStatus.parsedBody.status === expectState) {
        print(`${GREEN}${Date()} DONE ${jobMessage} ${JSON.stringify(jobStatus)}${RESET}`);
        return true;
      }
      count += 1;
    }
  }

  resignLeaderShip(dbServer) {
    let frontend = this.arangods.filter(arangod => {return arangod.isFrontend();})[0];
    print(`${Date()} resigning leaderships from ${dbServer.name} via ${frontend.name}`);
    // make sure the connection is propper:
    frontend._disconnect();
    frontend.connect();

    let result;
    while (true) {
      while (true) {
        result = arango.POST_RAW('/_admin/cluster/resignLeadership',
                                 { "server": dbServer.shortName, "undoMoves": false });
        // BTS-2329: is 500 a valid code here? and what to do?
        if (result.code !== 500) {
          print(`${Date()} retrying resign leadership - ${result.code} - ${JSON.stringify(result.parsedBody)}`);
          break;
        }
      }
      if (result.code !== 202) {
        throw new Error(`failed to resign ${dbServer.name} (${dbServer.shortName}) from leadership via ${frontend.name}: ${JSON.stringify(result)}`);
      }
      if (this.waitForAgencyJob(
        result.parsedBody.id, (this.options.isInstrumented) ? 10000 : 1000,
        `resign ${dbServer.name} from leadership via ${frontend.name}:`)) {
        return;
      }
    }
  }

  moveShard(database, collection, shard, fromServer, toServer, timeout=600, isLeader=undefined, remainsFollower=undefined, expectStatus='Finished') {
    let body = {
      database,
      collection,
      shard,
      'fromServer': (typeof(fromServer) === "string") ? fromServer : fromServer.id,
      'toServer': (typeof(toServer) === "string") ? toServer: toServer.id
    };
    if (isLeader !== undefined) {
      body['isLeader'] = isLeader;
    }
    if (remainsFollower !== undefined) {
      body['remainsFollower'] = remainsFollower;
    }
    // Now wait until the job we triggered is finished:
    const msg = `moveShard in _db/${database}/${collection}/${shard} from ${fromServer.name}/${body.fromServer} to ${toServer.name}/${body.toServer}:`;
    let result = arango.POST_RAW("/_admin/cluster/moveShard", body);
    if (result.code !== 202 ||
        !result.hasOwnProperty('parsedBody') ||
        !result.parsedBody.hasOwnProperty('id')) {
      throw new Error(`IM.moveShard failed with ${result.code} - ${msg} ${JSON.stringify(result)}`);
    }
    if (timeout < 0) {
      return result.parsedBody.id;
    }
    if (this.waitForAgencyJob(
      result.parsedBody.id,
      timeout * 10,
      msg,
      expectStatus)) {
      return true;
    }
    return false;
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief shuts down an instance
  // //////////////////////////////////////////////////////////////////////////////

  shutdownInstance (forceTerminate, moreReason="") {
    if (forceTerminate === undefined) {
      forceTerminate = false;
    }
    if (this.options.rbac && typeof this.options.rbac !== "string") {
      killExternal(this.rbacInstance.pid);
      statusExternal(this.rbacInstance.pid, true);
    }
    let timeoutReached = SetGlobalExecutionDeadlineTo(0.0);
    if (timeoutReached) {
      print(RED + Date() + ' Deadline reached! Forcefully shutting down!' + RESET);
      moreReason += "Deadline reached! ";
      this.arangods.forEach(arangod => { arangod.serverCrashedLocal = true;});
      forceTerminate = true;
    }
    this.agencyMgr.dumpAgencyIfNotYet(forceTerminate, timeoutReached);
    try {
      if (forceTerminate) {
        return this._forceTerminate(moreReason);
      } else {
        return this._shutdownInstance();
      }
    }
    catch (e) {
      if (e instanceof ArangoError && e.errorNum === errors.ERROR_DISABLED.code) {
        let timeoutReached = SetGlobalExecutionDeadlineTo(0.0);
        if (timeoutReached) {
          print(RED + Date() + ' Deadline reached during shutdown! Forcefully shutting down NOW!' + RESET);
          moreReason += "Deadline reached! ";
        }
        return this._forceTerminate(true, moreReason);
      } else {
        print("caught error during shutdown: " + e);
        print(e.stack);
      }
    }
    return false;
  }

  _forceTerminate(moreReason="") {
    if (!this.options.coreCheck && !this.options.setInterruptable) {
      print("Interactive mode: SIGABRT killing all arangods");
    } else {
      print("Aggregating coredumps");
    }
    this.arangods.forEach((arangod) => {
      arangod.killWithCoreDump('force terminating');
    });
    this.arangods.forEach((arangod) => {
      arangod.aggregateDebugger();
    });
    let lines = this.readImportantLogLines();
    if (lines !== {} ) {
      rp.addFailRunsMessage("found log relevant log-lines: \n" + yaml.safeDump(lines));
    }
    return true;
  }

  _setMaintenance(onOff) {
    let shutdownSuccess = true;
    try {
      // send a maintenance request to any of the coordinators, so that
      // no failed server/failed follower jobs will be started on shutdown
      let coords = this.arangods.filter(arangod =>
        arangod.isRole(instanceRole.coordinator) &&
          (arangod.exitStatus !== null));
      if (coords.length > 0) {
        let postBody = onOff ? "on" : "off";
        if (!this.options.noStartStopLogs) {
          print(`${coords[0].url}/_admin/cluster/maintenance => ${postBody}`);
        }
        coords[0].toThisInstance(() => {
          arango.PUT("/_admin/cluster/maintenance", JSON.stringify(postBody));
        });
      }
    } catch (err) {
      print(`${Date()} error while setting cluster maintenance mode:${err}\n${err.stack}`);
      shutdownSuccess = false;
    }
    return shutdownSuccess;
  }

  _shutdownInstance (moreReason="") {
    let forceTerminate = false;
    let crashed = false;
    let shutdownSuccess = !forceTerminate;

    // we need to find the leading server
    let allAlive = true;
    this.arangods.forEach(arangod => {
      if (arangod.pid === null) {
        allAlive = false;
      }});
    if (!allAlive) {
      return this._forceTerminate("not all instances are alive!");
    }

    if (!forceTerminate && !this.checkInstanceAlive()) {
      print(Date() + ' Server already dead, doing nothing. This shouldn\'t happen?');
    }

    if (!forceTerminate) {
      shutdownSuccess &&= this._setMaintenance(true);
    }

    this.stopClusterHealthMonitor();
    // Shut down all non-agency servers:

    let toShutdown = this.arangods.slice().reverse();
    if (!this.options.noStartStopLogs) {
      print(Date() + ' Shutdown order: \n' + yaml.safeDump(this._getNames(toShutdown)));
    }
    let nonAgenciesCount = this.arangods.filter(arangod => {
      if ((arangod.exitStatus !== null) &&
          (arangod.exitStatus.status !== 'RUNNING')) {
        return false;
      }
      return !arangod.isAgent();
    }).length;
    let timeout = 666;
    if (this.options.valgrind) {
      timeout *= 10;
    }
    if (this.options.sanitizer) {
      timeout *= 2;
    }

    if (toShutdown.length > 0) {
      this.agencyMgr.dumpAgency();
    }
    if (forceTerminate) {
      return this._forceTerminate(moreReason);
    }

    var shutdownTime = time();
    while (toShutdown.length > 0) {
      toShutdown = toShutdown.filter(arangod => {
        if (arangod.exitStatus === null) {
          if ((nonAgenciesCount > 0) && arangod.isAgent()) {
            return true;
          }
          arangod.shutdownArangod(false);
          arangod.exitStatus = {
            status: 'RUNNING'
          };

          if (!this.options.noStartStopLogs) {
            print(Date() + " Commanded shut down: " + arangod.name);
          }
          return true;
        }
        if (arangod.isRunning()) {
          let localTimeout = timeout;
          if (arangod.isAgent()) {
            localTimeout = localTimeout + 60;
          }
          if ((time() - shutdownTime) > localTimeout) {
            print(Date() + ' forcefully terminating ' + yaml.safeDump(arangod.getStructure()) +
                  ' after ' + timeout + 's grace period; marking crashy.');
            this.agencyMgr.dumpAgency();
            arangod.serverCrashedLocal = true;
            shutdownSuccess = false;
            arangod.dumpAsyncRegistry('shutdown timeout');
            arangod.killWithCoreDump(`taking coredump because of timeout ${time()} - ${shutdownTime}) > ${localTimeout} during shutdown`);
            crashUtils.aggregateDebugger(arangod, this.options);
            crashed = true;
            if (!arangod.isAgent()) {
              nonAgenciesCount--;
            }
            return false;
          } else {
            return true;
          }
        } else if ((arangod.exitStatus !== null) && (arangod.exitStatus.status !== 'TERMINATED')) {
          if (!arangod.isAgent()) {
            nonAgenciesCount--;
          }
          if (arangod.exitStatus.hasOwnProperty('signal') || arangod.exitStatus.hasOwnProperty('monitor')) {
            arangod.analyzeServerCrash('instance "' + arangod.name + '" Shutdown - ' + arangod.exitStatus.signal);
            print(Date() + " shutdownInstance: Marking crashy - " + JSON.stringify(arangod.getStructure()));
            arangod.serverCrashedLocal = true;
            shutdownSuccess = false;
          }
        } else {
          if (!arangod.isAgent()) {
            nonAgenciesCount--;
          }
          if (!this.options.noStartStopLogs) {
            print(Date() + ' Server "' + arangod.name + '" shutdown: Success: pid', arangod.pid);
          }
          return false;
        }
      });
      if (toShutdown.length > 0) {
        this.printStillRunningProcessInfo();
        wait(1, false);
      }
    }
    if (!this.options.skipLogAnalysis) {
      this.arangods.forEach(arangod => {
        let errorEntries = arangod.readImportantLogLines();
        if (Object.keys(errorEntries).length > 0) {
          print(Date() + ' Found messages in the server logs: \n' +
                yaml.safeDump(errorEntries));
        }
      });
    }
    this.arangods.forEach(arangod => {
      arangod.readAssertLogLines(this.expectAsserts);
      if (arangod.exitStatus && arangod.exitStatus.exit !== 0) {
        print(`${RED}arangod "${arangod.instanceRole}" with pid ${arangod.pid} exited with exit code ${arangod.exitStatus.exit} - flipping result to failed!${RESET}`);
        shutdownSuccess = false;
      }
    });
    this.cleanup = this.cleanup && shutdownSuccess;
    return shutdownSuccess;
  }
  launchFinalize(startTime) {
    {//if (!this.options.cluster && !this.options.agency) {
      let deadline = time() + seconds(this.startupMaxCount / 4);
      this.arangods.forEach(arangod => {
        try {
          arangod.pingUntilReady(deadline);
        } catch (e) {
          this.arangods.forEach( arangod => {
            let status = arangod.status(false);
            if (status.status !== "RUNNING") {
              throw new Error(`Arangod ${arangod.pid} exited instantly! Status: ${JSON.stringify(status)} ${e}\n${e.stack}\n${JSON.stringify(arangod.getStructure())}`);
            }
          });
          print(Date() + " caught exception: " + e.message);
        }
      });
    }
    this.setEndpoints();
    this.printProcessInfo(startTime);
    if (this.options.sleepBeforeStart > 0) {
      console.log("sleeping for " + this.options.sleepBeforeStart);
      sleep(this.options.sleepBeforeStart);
    }
    this.spawnClusterHealthMonitor();
    if (this.options.cluster) {
      this._checkServersGOOD();
    }
    this.reconnect(false);
  }

  reStartInstance(moreArgs) {
    if (moreArgs === undefined) {
      moreArgs = {};
    }
    const startTime = time();
    this.addArgs = _.defaults(this.addArgs, moreArgs);
    if (moreArgs.hasOwnProperty('server.jwt-secret')) {
      this.jwt_secret = moreArgs['server.jwt-secret'];
      // _.defaults() above won't replace a secret set by the first launch
      // (e.g. the cluster default), but consumers read it from addArgs.
      this.addArgs['server.jwt-secret'] = this.jwt_secret;
      this.arangods.forEach(arangod => {
        if (arangod.args.hasOwnProperty('server.jwt-secret-keyfile')) {
          delete arangod.args['server.jwt-secret-keyfile'];
        } else if (arangod.args.hasOwnProperty('server.jwt-secret-folder')) {
          delete arangod.args['server.jwt-secret-folder'];
        }
      });
    }
    if (moreArgs.hasOwnProperty('server.jwt-secret-folder')) {
      let files = fs.list(moreArgs['server.jwt-secret-folder']);
      files = files.sort();
      this.jwt_secret = fs.read(fs.join(moreArgs['server.jwt-secret-folder'], files[0])).trim();
    }

    this.JWT = inst.encodeJWTSecret(this.jwt_secret);
    this.arangods.forEach(arangod => {
      arangod._flushPid();

      arangod.jwt_secret = this.jwt_secret;
    });

    let success = true;
    this.instanceRoles.forEach(instanceRole  => {
      this.arangods.forEach(arangod => {
        arangod.restartIfType(instanceRole, moreArgs, JSON.stringify(this.getStructure()));
        this.agencyMgr.detectAgencyAlive();
      });
    });
    this.launchFinalize(startTime);
  }

  upgradeCycleInstance(waitForShardsInSync, hooks) {
    /// TODO:             self._check_for_shards_in_sync()
    let haveMaintainance = false;
    this.instanceRoles.forEach(role => {
      let hook = `${role}Before`;
      if (hooks.hasOwnProperty(hook)) {
        hooks[hook]();
      }
      this.arangods.forEach(arangod => {
        if (arangod.isRole(role)) {
          print(`${Date()} upgrading ${arangod.name}`);
          print(`${Date()} stopping ${arangod.name}`);
          if (arangod.isRole(instanceRole.dbServer)) {
            this.resignLeaderShip(arangod);
            sleep(30); // BTS-1965
            this._setMaintenance(true);
            haveMaintainance = true;
          }
          arangod.shutdownArangod(false);
          while (arangod.isRunning()) {
            print(".");
            sleep(1);
          }
          print(`${Date()} upgrading ${arangod.name}`);
          arangod.runUpgrade(JSON.stringify(this.getStructure()));
          print(`${Date()} relaunching ${arangod.name}`);
          arangod.restartOneInstance(null, JSON.stringify(this.getStructure()));
          if (haveMaintainance) {
            haveMaintainance = false;
            this._setMaintenance(false);
          }
          if (arangod.isRole(instanceRole.agent)) {
            print("running agency health check");
            this.agencyMgr.detectAgencyAlive(true);
          }
        }
        hook = `${role}OneDone`;
        if (hooks.hasOwnProperty(hook)) {
          hooks[hook]();
        }
      });
      hook = `${role}Done`;
      if (hooks.hasOwnProperty(hook)) {
        hooks[hook]();
      }
    });
  }
  // //////////////////////////////////////////////////////////////////////////////
  // / @brief check SUT health inbetween
  // //////////////////////////////////////////////////////////////////////////////

  detectShouldBeRunning() {
    let ret = true;
    this.arangods.forEach(arangod => { ret = ret && arangod.pid !== null; } );
    return ret;
  }

  checkUptime () {
    let ret = {};
    this.arangods.forEach(arangod => {
      let reply = arangod.toThisInstance(() => {
        return arango.GET_RAW('/_admin/statistics');
      });
      if (reply.code !== 200 || reply.parsedBody.error) {
        throw new Error("unable to get statistics reply: " + JSON.stringify(reply));
      }

      ret [ arangod.name ] = reply.parsedBody.server.uptime;
    });
    return ret;
  }

  _checkServersGOOD() {
    let name = '';
    try {
      name = "global health check";
      const health = clusterHealth();
      return this.arangods.every((arangod) => {
        let ret = arangod.checkServerGood(health);
        name += ret[0];
        return ret[1];
      });
    } catch(e) {
      print(`${RED} Error checking cluster health '${name}' => '${e}'\n${e.stack}\n${arango.getEndpoint()}${RESET}`);
      return false;
    }
    return true;
  }

  // skipHealthCheck can be set to true to avoid a call to /_admin/cluster/health
  // on the coordinator. This is necessary if only the agency is running yet.
  checkInstanceAlive({skipHealthCheck = false} = {}) {
    this.arangods.forEach(arangod => { arangod.netstat = {'in':{}, 'out': {}};});
    try {
      this.gatherNetstat();
      if (!this.options.noStartStopLogs) {
        this.printNetstat();
      }
    } catch (ex) {
      let timeout = SetGlobalExecutionDeadlineTo(0.0);
      let moreReason = ": " + ex.message;
      if (timeout) {
        moreReason = "because of :" + ex.message;
      }
      print(RED + 'netstat gathering has thrown: ' + moreReason);
      print(ex, ex.stack);
      print(RESET);
      this.cleanup = false;
      return this._forceTerminate("Abort during Health Check SUT netstat gathering " + moreReason);
    }

    let rc = this.arangods.reduce((previous, arangod) => {
      let ret = arangod.checkArangoAlive();
      if (!ret) {
        this.message += arangod.message;
      }
      return previous && ret;
    }, true);
    if (rc && this.options.cluster && !skipHealthCheck && this.arangods.length > 1) {
      const checkAllAlive = () => this.arangods.every(arangod => arangod.checkArangoAlive());
      let first = true;
      rc = false;
      for (
        const start = Date.now();
        !rc && Date.now() < start + seconds(60) && checkAllAlive();
      ) {
        this.reconnect(true);
        rc = this._checkServersGOOD();
        if (first) {
          if (!this.options.noStartStopLogs) {
            print(RESET + "Waiting for all servers to go GOOD...");
          }
          first = false;
        }
        if (rc) {
          break;
        } else {
          sleep(1);
        }
      }
    }
    if (!rc) {
      this.agencyMgr.dumpAgency();
      print(Date() + ' If cluster - will now start killing the rest.');
      this.arangods.forEach((arangod) => {
        print(Date() + " Killing in the name of: ");
        arangod.killWithCoreDump("health check failed, aborting everything");
      });
      this.arangods.forEach((arangod) => {
        crashUtils.aggregateDebugger(arangod, this.options);
        arangod.waitForExitAfterDebugKill();
      });
    } else {
      this.reconnect(false);
    }
    return rc;
  }

  checkClusterAlive() {
    let httpOptions = inst.makeAuthorizationHeaders(this.options, this.jwt_secret);
    httpOptions.returnBodyOnError = true;
    let count = 0;
    while (true) {
      ++count;
      this.arangods.forEach(arangod => {
        if (arangod.pid === null) {
          // not yet launched.
          return;
        }
        if (arangod.suspended || arangod.upAndRunning) {
          // just fake the availability here
          arangod.upAndRunning = true;
          return;
        }
        if (!this.options.noStartStopLogs) {
          print(Date() + " tickeling cluster node " + arangod.url + " - " + arangod.name);
        }
        let url = arangod.url;
        if (!this.options.skipServerJS && arangod.isRole(instanceRole.coordinator) && arangod.args["javascript.enabled"] !== "false") {
          url += '/_api/foxx';
          httpOptions.method = 'GET';
        } else {
          url += '/_api/version';
          httpOptions.method = 'POST';
        }
        const reply = download(url, '', httpOptions);
        if (!this.options.noStartStopLogs) {
          print(`Server reply to ${url}: ${JSON.stringify(reply)}`);
        }
        if (!reply.error && reply.code === 200) {
          arangod.pingUntilReady(time() + seconds(60));
          arangod.upAndRunning = true;
          return true;
        }
        try {
          if (reply.code === 403) {
            let parsedBody = JSON.parse(reply.body);
            if (parsedBody.errorNum === errors.ERROR_SERVICE_API_DISABLED.code) {
              if (!this.options.noStartStopLogs) {
                print("service API disabled, continuing.");
              }
              arangod.upAndRunning = true;
              return true;
            }
          }
        } catch (e) {
          print(RED + Date() + " failed to parse server reply: " + JSON.stringify(reply));
        }

        if (arangod.pid !== null && !arangod.checkArangoAlive()) {
          this.arangods.forEach(arangod => {
            if ((arangod.exitStatus === null) ||
                (arangod.exitStatus.status === 'RUNNING')) {
              // arangod.killWithCoreDump();
              arangod.processSanitizerReports();
              arangod.exitStatus = killExternal(arangod.pid, termSignal);
            }
            arangod.analyzeServerCrash('startup timeout; forcefully terminating ' + arangod.name + ' with pid: ' + arangod.pid);
          });

          throw new Error(`cluster startup: pid ${arangod.pid} no longer alive! bailing out!`);
        }
        wait(0.5, false);
        return true;
      });

      let upAndRunning = 0;
      this.arangods.forEach(arangod => {
        if (arangod.upAndRunning || arangod.pid === null) {
          upAndRunning += 1;
        }
      });
      if (upAndRunning === this.arangods.length) {
        break;
      }

      // Didn't startup in 10 minutes? kill it, give up.
      if (count > 1200) {
        this.arangods.forEach(arangod => {
          arangod.killWithCoreDump('startup timeout; forcefully terminating ' + arangod.name + ' with pid: ' + arangod.pid);
        });
        this.arangods.forEach((arangod) => {
          crashUtils.aggregateDebugger(arangod, this.options);
          arangod.waitForExitAfterDebugKill();
        });
        this.cleanup = false;
        throw new Error('cluster startup timed out after 10 minutes!');
      }
    }

    if (!this.options.noStartStopLogs) {
      print("Determining server IDs");
    }
    this.arangods.forEach(arangod => {
      if (arangod.suspended || arangod.pid === null) {
        return;
      }
      // agents don't support the ID call...
      if (!arangod.isAgent() &&
          !arangod.isRole(instanceRole.single)) {
        let reply;
        try {
          httpOptions.method = 'GET';
          reply = download(arangod.url + '/_db/_system/_admin/server/id', '', httpOptions);
        } catch (e) {
          print(RED + Date() + " error requesting server '" + JSON.stringify(arangod.getStructure()) + "' Error: " + JSON.stringify(e) + RESET);
          if (e instanceof ArangoError && e.message.search('Connection reset by peer') >= 0) {
            httpOptions.method = 'GET';
            sleep(5);
            reply = download(arangod.url + '/_db/_system/_admin/server/id', '', httpOptions);
          } else {
            throw e;
          }
        }
        if (reply.error || reply.code !== 200) {
          throw new Error("Server has no detectable ID! " +
                          JSON.stringify(reply) + "\n" +
                          JSON.stringify(arangod.getStructure()));
        }
        let res = JSON.parse(reply.body);
        arangod.id = res['id'];
      }
    });
  }

  waitForAllShardsInSync() {
    if (!this.options.cluster) {
      return true;
    }
    print(`${CYAN}${Date()} waitForAllShardsInSync${RESET}`);
    let count = 0;
    let collections = [];
    let dbs = db._databases();
    while (count < 500) {
      let dbsOk = 0;
      dbs.forEach(oneDb => {
        db._useDatabase(oneDb);
        collections = [];
        let found = 0;
        let shardDist = arango.GET("/_admin/cluster/shardDistribution");
        if (shardDist.code !== 200 || typeof shardDist.results !== "object") {
          ++count;
          return;
        }
        let cols = Object.keys(shardDist.results);
        cols.forEach((c) => {
          let col = shardDist.results[c];
          let shards = Object.keys(col.Plan);
          shards.forEach((s) => {
            try {
              if (!col.Current.hasOwnProperty(s) || (col.Plan[s].leader !== col.Current[s].leader)) {
                ++found;
                collections.push([c, s]);
              }
            } catch (ex) {
              print(`${Date()}${s}`);
              print(`${Date()}${JSON.stringify(col)}`);
              print(`${Date()}${ex}`);
            }
          });
        });
        if (found > 0) {
          print(`${Date()} 015: ${found} found - Waiting - ${JSON.stringify(collections)}`);
          internal.sleep(1);
          count += 1;
        } else {
          dbsOk += 1;
          print(`${CYAN}${Date()} waitForAllShardsInSync done.${RESET}`);
          return;
        }
      });
      if (dbs.length === dbsOk) {
        break;
      }
    }
    if (count >= 500) {
      print(`${RED}${Date()} waitForAllShardsInSync FAILED.${RESET}`);
      return false;
    }
    return true;
  }

  // Runs the test's DDL, then blocks until every coordinator has loaded the
  // Plan it produced, so follow-up work starts from a converged cluster view.
  // Plan/Version is read from an agent, i.e. the agency's truth, so a
  // coordinator whose ClusterInfo missed a Plan update gets caught here.
  // The server side wait has no timeout of its own; we bound it client side
  // with one deadline shared by all coordinators.
  // Single server SUTs have no Plan to converge on: callback only, no wait.
  withPlanSync(callback, timeout = 5) {
    const result = callback();
    if (!this.options.cluster) {
      return result;
    }
    const deadline = time() + timeout;
    const planVersion = this.agencyMgr.getAt('Plan/Version');
    const lagging = this.arangods
      .filter(arangod => arangod.isRole(instanceRole.coordinator))
      .filter(coordinator => !coordinator.toThisInstance(() => {
        const remaining = deadline - time();
        if (remaining <= 0) {
          return false;
        }
        const oldTimeout = arango.timeout();
        try {
          arango.timeout(remaining);
          const res = arango.GET_RAW(
            `/_api/cluster/cluster-info/wait_for_plan_version/${planVersion}`);
          return res.code === 200;
        } finally {
          arango.timeout(oldTimeout);
        }
      }))
      .map(coordinator => coordinator.name);
    if (lagging.length > 0) {
      // the callback's DDL may well have succeeded; keep its status for the caller
      let err = new Error(`withPlanSync: ${lagging} did not reach Plan/Version ` +
                          `${planVersion} within ${timeout}s`);
      err.result = result;
      throw err;
    }
    return result;
  }

  stopServer(urlIDOrShortName) {
    if (urlIDOrShortName === undefined) {
      return;
    }
    this.arangods.forEach(arangod => {
      if (!arangod.matches(instanceRole.dbServer, urlIDOrShortName)) {
        return;
      }
      arangod.suspend();
    });
  }
  waitForServerFailed(serverId) {
    if (serverId === undefined) {
      return;
    }
    this.agencyMgr.waitFor(() => this.agencyMgr.serverFailed(serverId) );
  }
  stopServerWaitFailed(serverId) {
    this.stopServer(serverId);
    this.waitForServerFailed(serverId);
  }

  continueServer(urlIDOrShortName) {
    if (urlIDOrShortName === undefined) {
      return;
    }
    this.arangods.forEach(arangod => {
      if (!arangod.matches(instanceRole.dbServer, urlIDOrShortName)) {
        return;
      }
      arangod.resume();
    });
  }
  waitForServerOk(serverId) {
    if (serverId === undefined) {
      return;
    }
    this.agencyMgr.waitFor(() => this.agencyMgr.serverHealthy(serverId) );
  }
  continueServerWaitOk(serverId) {
    this.continueServer(serverId);
    this.waitForServerOk(serverId);
  }

  continueAllDBServersWaitOk() {
    this.arangods.forEach(arangod => {
      arangod.resume();
    });
    const allIds = this.arangods
      .filter(arangod => arangod.isRole(instanceRole.dbServer))
      .map(arangod => arangod.id);
    this.agencyMgr.waitFor(() => {
      let result = true;
      for (const id of allIds) {
        result = result && this.agencyMgr.serverHealthy(id);
      }
      return result;
    });
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief checks whether any instance has failure points set
  // //////////////////////////////////////////////////////////////////////////////

  checkServerFailurePoints() {
    let failurePoints = [];
    this.arangods.forEach(arangod => {
      let fp = arangod.debugGetFailurePoints();
      if (fp.length > 0) {
        failurePoints.push({
          "role": arangod.instanceRole,
          "pid":  arangod.pid,
          "database.directory": arangod['database.directory'],
          "failurePoints": fp
        });
      }
    });
    return failurePoints;
  }

  reconnect(privileged)
  {
    let passvoid = this.hasSetPassvoid ? this.options.password:undefined;
    if (this.jwt_secret !== ''  && (privileged || this.forceJWT)) {
      let deadline = time() + seconds(60);
      arango.reconnect(this.endpoint,
                       '_system',
                       undefined,
                       undefined,
                       time() < deadline,
                       this.jwt_secret);
      this.privConnectionHandle = arango.getConnectionHandle();
      return true;
    }
    if (this.options.hasOwnProperty('server')) {
      arango.reconnect(this.endpoint, '_system', 'root', passvoid);
      this.connectionHandle = arango.getConnectionHandle();
      return true;
    }

    try {
      if (this.endpoint !== null) {
        if (passvoid === undefined) {
          passvoid = '';
        }
        arango.reconnect(this.endpoint, '_system', 'root', passvoid);
        this.connectionHandle = arango.getConnectionHandle();
      } else {
        print("Don't have a frontend instance to connect to");
      }
    } catch (e) {
      print(RED + Date() + " error connecting '" + this.endpoint + "' Error: " + JSON.stringify(e) + RESET);
      if (e instanceof ArangoError && e.message.search('Connection reset by peer') >= 0) {
        arango.reconnect(this.endpoint, '_system', 'root',
                         this.hasSetPassvoid ? this.options.password: '');
        this.connectionHandle = arango.getConnectionHandle();
      } else if (e instanceof ArangoError && e.message.search('service unavailable due to startup or maintenance mode') >= 0) {
        arango.reconnect(this.endpoint, '_system', 'root',
                         this.hasSetPassvoid ? this.options.password: '');
        this.connectionHandle = arango.getConnectionHandle();
      } else {
        throw e;
      }
    }
    return true;
  }
  /// make arangosh use HTTP, HTTP2 according to option
  findEndpoint() {
    let endpoint = this.endpoint;
    if (this.options.http2) {
      if (this.options.protocol === 'ssl') {
        endpoint = endpoint.replace(/.*\/\//, 'h2+ssl://');
      } else {
        endpoint = endpoint.replace(/.*\/\//, 'h2://');
      }
    }
    print("using endpoint ", endpoint);
    return endpoint;
  }

  setEndpoints() {
    if (this.options.cluster) {
      this.arangods.forEach(arangod => {
        if (arangod.isRole(instanceRole.coordinator)) {
          this.urls.push(arangod.url);
          this.endpoints.push(arangod.endpoint);
          this.endpointPorts.push(arangod.port);
        }
      });
      if (this.endpoints.length === 0) {
        throw new Error("Unable to find coordinator!");
      }
      this.url = this.urls[0];
      this.endpoint = this.endpoints[0];
      this.endpointPort = this.endpointPorts[0];
    } else if (this.options.agency) {
      this.arangods.forEach(arangod => {
        this.urls.push(arangod.url);
        this.endpoints.push(arangod.endpoint);
        this.endpointPorts.push(arangod.port);
      });
      this.url = this.urls[0];
      this.endpoint = this.endpoints[0];
      this.endpointPort = this.endpointPorts[0];
    } else {
      this.endpoints = [this.endpoint];
      this.urls = [this.url];
      this.endpointPort = this.arangods[0].port;
    }
  }

  setLeader(database, logId, newLeader) {
    const res = arango.POST_RAW(`/_db/${database}/_api/log/${logId}/leader/${newLeader}`, '');
    arangosh.checkRequestResult(res);
    return res.result;
  }

  unsetLeader(database, logId) {
    const res = arango.DELETE(`/_db/${database}/_api/log/${logId}/leader`);
    arangosh.checkRequestResult(res);
    return res.result;
  }

  /////////////////////////////////////////////////////////////////////////////////////////
  /////////////////////////////////////////////////////////////////////////////////////////
  /////////////////////////////////////////////////////////////////////////////////////////
  /////////////                Utility functionality                             ////////////////////
  /////////////////////////////////////////////////////////////////////////////////////////
  /////////////////////////////////////////////////////////////////////////////////////////
  /////////////////////////////////////////////////////////////////////////////////////////
  printProcessInfo(startTime) {
    if (this.options.noStartStopLogs) {
      return;
    }
    print(CYAN + Date() + ' up and running in ' + (time() - startTime) + ' seconds' + RESET);
    var ports = [];
    var processInfo = [];
    this.arangods.forEach(arangod => {
      processInfo.push(arangod.getProcessInfo(ports));
    });
    print(processInfo.join('\n') + '\n');
  }
  printStillRunningProcessInfo() {
    if (this.options.noStartStopLogs) {
      return;
    }
    let roles = {};
    // TODO
    this.arangods.forEach(arangod => {
      if (!roles.hasOwnProperty(arangod.instanceRole)) {
        roles[arangod.instanceRole] = 0;
      }
      ++roles[arangod.instanceRole];
    });
    let roleNames = [];
    for (let r in roles) {
      // e.g. 2 + coordinator + (s)
      roleNames.push(roles[r] + ' ' + r + '(s)');
    }
    print(roleNames.join(', ') + ' are still running...');
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief manage package capture of this instance
  // //////////////////////////////////////////////////////////////////////////////

  launchTcpDump(name) {
    if (this.options.sniff === undefined || this.options.sniff === false) {
      return true;
    }
    this.options.cleanup = false;
    let device = 'lo';
    if (this.options.sniffDevice !== undefined) {
      device = this.options.sniffDevice;
    }

    let prog = 'tcpdump';
    if (this.options.sniffProgram !== undefined) {
      prog = this.options.sniffProgram;
    }

    let pcapFile = fs.join(this.rootDir, name + 'out.pcap');
    let args;
    if (prog === 'ngrep') {
      args = ['-l', '-Wbyline', '-d', device];
    } else {
      args = ['-ni', device, '-s0', '-w', pcapFile];
    }
    let count = 0;
    this.arangods.forEach(arangod => {
      if (!this.options.sniffAgency && arangod.isAgent()){
        return;
      }
      if (!this.options.sniffDBServers && arangod.isRole(instanceRole.dbServer)) {
        return;
      }
      if (count > 0) {
        args.push('or');
      }
      args.push('port');
      args.push(arangod.port);
      count ++;
    });

    if (this.options.sniff === 'sudo') {
      args.unshift(prog);
      prog = 'sudo';
    }
    print(CYAN + 'launching ' + prog + ' ' + JSON.stringify(args) + RESET);
    try {
      this.tcpdump = executeExternal(prog, args);
      sleep(5);
      let exitStatus = statusExternal(this.tcpdump.pid, false);
      if (exitStatus.status !== "RUNNING") {
        crashUtils.GDB_OUTPUT += `Failed to launch tcpdump: ${JSON.stringify(exitStatus)} '${prog}' ${JSON.stringify(args)}`;
        this.tcpdump = null;
        return false;
      }
    } catch (x) {
      crashUtils.GDB_OUTPUT += `Failed to launch tcpdump: ${x.message} ${prog} ${JSON.stringify(args)}`;
      return false;
    }
    return true;
  }
  stopTcpDump() {
    if (this.tcpdump !== null) {
      print(CYAN + "Stopping tcpdump" + RESET);
      killExternal(this.tcpdump.pid);
      try {
        statusExternal(this.tcpdump.pid, true);
      } catch (x)
      {
        print(Date() + ' wasn\'t able to stop tcpdump: ' + x.message );
      }
      this.tcpdump = null;
    }
  }

  triggerMetrics() {
    let count = 0;
    this.arangods.forEach(arangod => {
      if (arangod.isRole(instanceRole.coordinator)) {
        if (count === 0) {
          arangod.getRawMetric('?mode=write_global');
        } else {
          arangod.getRawMetric('?mode=trigger_global');
        }
        count += 1;
      }
    });
    if (count > 0) {
      require("internal").sleep(2);
    }
  }

  getMetric(gaugeName) {
    return this.arangods.filter(arangod => {
      return arangod.isFrontend();
    })[0].getMetric(gaugeName);
  }

  getAllMetricsByName(gaugeName) {
    let ret = [];
    this.triggerMetrics();
    this.arangods.forEach(arangod => {
      if (!arangod.isAgent() && !arangod.isRole(instanceRole.coordinator)) {
        ret.push(arangod.getMetric(gaugeName));
      }
    });
    return ret;
  }


  // //////////////////////////////////////////////////////////////////////////////
  // / @brief get process stats over the SUT
  // //////////////////////////////////////////////////////////////////////////////
  initProcessStats() {
    this.arangods.forEach((arangod) => { arangod.getProcessStats();  });
  }

  getDeltaProcessStats(instanceInfo) {
    try {
      let deltaStats = {};
      let deltaSum = {};
      this.arangods.forEach((arangod) => {
        let oneDeltaStats = arangod.getDeltaProcessStats();
        for (let key in oneDeltaStats) {
          if (deltaSum.hasOwnProperty(key)) {
            deltaSum[key] += oneDeltaStats[key];
          } else {
            deltaSum[key] = oneDeltaStats[key];
          }
        }
      });
      deltaStats['sum_servers'] = deltaSum;
      return deltaStats;
    }
    catch (x) {
      print("aborting stats generation: " + x);
      return {};
    }
  }

  summarizeStats(deltaStats) {
    let sumStats = {};
    for (let instance in deltaStats) {
      for (let key in deltaStats[instance]) {
        if (!sumStats.hasOwnProperty(key)) {
          sumStats[key] = 0;
        }
        sumStats[key] += deltaStats[instance][key];
      }
    }
    return sumStats;
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief memory profiling infrastructure
  // //////////////////////////////////////////////////////////////////////////////

  getMemProfSnapshot(instanceInfo, options, counter) {
    if (this.options.memprof) {
      this.arangods.forEach(arangod => {
        arangod.getMemProfSnapshot();
      });
    }
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief save the async registries of all running instances, to analyse
  // /        requests that hang
  // //////////////////////////////////////////////////////////////////////////////

  dumpAsyncRegistries(reason) {
    this.arangods.forEach(arangod => {
      arangod.dumpAsyncRegistry(reason);
    });
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief sanitizer reports of all instances written since the previous call,
  // /        or null if none
  // //////////////////////////////////////////////////////////////////////////////

  getNewSanitizerReports() {
    const reports = this.arangods
          .map(arangod => arangod.getNewSanitizerReports())
          .filter(report => report !== null);
    return reports.length > 0 ? reports : null;
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief check how many sockets the SUT uses
  // //////////////////////////////////////////////////////////////////////////////
  gatherNetstat() {
    let obj = this;
    netstat({platform: process.platform}, function (data) {
      // skip server ports, we know what we bound.
      if (data.state !== 'LISTEN') {
        obj.arangods.forEach(arangod => arangod.checkNetstat(data));
      }
    });
  }

  getNetstat() {
    let ret = {};
    this.arangods.forEach( arangod => {
      ret[arangod.name] = arangod.netstat;;
    });
    return ret;
  }

  printNetstat() {
    this.arangods.forEach( arangod => {
      print(arangod.name + " => " + JSON.stringify(arangod.netstat));
    });
  }

  // //////////////////////////////////////////////////////////////////////////////
  // / @brief record the resource usage of the SUT
  // //////////////////////////////////////////////////////////////////////////////
  spawnClusterHealthMonitor() {
    if ((this.options.cluster || this.options.agency) &&
        !this.hasOwnProperty('clusterHealthMonitor') &&
        !this.options.disableClusterMonitor) {
      print("spawning cluster health inspector");
      const ct = require('@arangodb/testutils/client-tools');
      internal.env.INSTANCEINFO = JSON.stringify(this.getStructure());
      internal.env.OPTIONS = JSON.stringify(this.options);
      let tmp = internal.env.TEMP;
      internal.env.TMP = this.rootDir;
      internal.env.TEMP = this.rootDir;
      let args = ct.makeArgs.arangosh(this.options);
      args['javascript.allow-external-process-control'] =  true;
      args['javascript.execute'] = fs.join('js', 'client', 'modules', '@arangodb', 'testutils', 'clusterstats.js');
      const argv = toArgv(args);
      this.clusterHealthMonitor = executeExternal(pu.ARANGOSH_BIN, argv);
      this.clusterHealthMonitorFile = fs.join(this.rootDir, 'stats.jsonl');
      internal.env.TMP = tmp;
      internal.env.TEMP = tmp;
    }
    if (!this.options.disableClusterMonitor) {
      this.initProcessStats();
    }
  }
  stopClusterHealthMonitor() {
    if (this.hasOwnProperty('clusterHealthMonitor')) {
      try {
        this.clusterHealthMonitor['kill'] = killExternal(this.clusterHealthMonitor.pid);
        this.clusterHealthMonitor['statusExternal'] = statusExternal(this.clusterHealthMonitor.pid, true);
      }
      catch (x) {
        print(x);
      }
    }
  }
}

exports.instanceManager = instanceManager;
exports.registerOptions = function(optionsDefaults, optionsDocumentation, optionHandlers) {
  let memory;
  if (fs.exists("/proc/meminfo")) {
    let f = fs.read("/proc/meminfo");
    const search = 'MemTotal:';
    let pos = f.search(search);
    memory = parseInt(f.slice(pos + search.length)) * 1024; // meminfo value is in kB
    print(`defaulting memory to ${memory}`);
  }
  tu.CopyIntoObject(optionsDefaults, {
    'memory': memory,
    'singles': 1, // internal only
    'coordinators': 1,
    'dbServers': 2,
    'disableClusterMonitor': true,
    'encryptionAtRest': true,
    'extraArgs': {},
    'cluster': false,
    'forceOneShard': false,
    'rbac': false,
    'sniff': false,
    'sniffAgency': true,
    'sniffDBServers': true,
    'sniffDevice': undefined,
    'sniffProgram': undefined,
    'sniffFilter': undefined,
    'sleepBeforeStart' : 0,
    'memprof': false,
    'valgrind': false,
    'valgrindFileBase': '',
    'valgrindArgs': {},
    'valgrindHosts': false,
  });

  tu.CopyIntoList(optionsDocumentation, [
    ' SUT configuration properties:',
    '   - `memory`: amount of Host memory to distribute amongst the arangods',
    '   - `encryptionAtRest`: enable on disk encryption, enterprise only',
    '   - `cluster`: if set to true the tests are run with a cluster',
    '   - `forceOneShard`: if set to true the tests are run with a OneShard (EE only) cluster, requires cluster option to be set to true',
    '   - `dbServers`: number of DB-Servers to use',
    '   - `coordinators`: number coordinators to use',
    '   - `extraArgs`: list of extra commandline arguments to add to arangod',
    '   - `rbac`: whether to launch the SUT with a dummy RBAC server, or the URL of the RBAC server to connect to',
    '',
    ' SUT monitoring',
    '   - `sleepBeforeStart` : sleep at tcpdump info - use this to dump traffic or attach debugger',
    '   - `disableClusterMonitor`: if set to false, an arangosh is started that will send',
    '                              keepalive requests to all cluster instances, and report on error',
    ' SUT debugging',
    '   - `server`: server_url (e.g. tcp://127.0.0.1:8529) for external server',
    '   - `serverRoot`: directory where data/ points into the db server. Use in',
    '                   conjunction with "server".',
    '   - `memprof`: take snapshots (requries memprof enabled build)',
    '',
    ' SUT packet capturing:',
    '   - `sniff`: if we should try to launch tcpdump / windump for a testrun',
    '              false / true / sudo',
    '   - `sniffDevice`: the device tcpdump / tshark should use',
    '   - `sniffProgram`: specify your own programm',
    '   - `sniffAgency`: when sniffing cluster, sniff agency traffic too? (true)',
    '   - `sniffDBServers`: when sniffing cluster, sniff dbserver traffic too? (true)',
    '   - `sniffFilter`: only launch tcpdump for tests matching this string',
    '',
    ' SUT & valgrind:',
    '   - `valgrind`: if set the programs are run with the valgrind',
    '     memory checker; should point to the valgrind executable',
    '   - `valgrindFileBase`: string to prepend to the report filename',
    '   - `valgrindArgs`: commandline parameters to add to valgrind',
    '   - valgrindHosts  - configure which clustercomponents to run using valgrind',
    '        Coordinator - flag to run Coordinator with valgrind',
    '        DBServer    - flag to run DBServers with valgrind',
    ''
  ]);
  optionHandlers.push(function(options) {
    if (options.forceOneShard) {
      if (!options.cluster) {
        throw new Error("need cluster enabled");
      }
    }
    if (options.memprof) {
      process.env['MALLOC_CONF'] = 'prof:true';
    }
    options.noStartStopLogs = !options.extremeVerbosity && options.noStartStopLogs;
  });
};
