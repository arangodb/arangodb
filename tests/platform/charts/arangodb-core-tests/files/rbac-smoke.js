/* jshint globalstrict:false, strict:false */
/* global arango, print */
'use strict';

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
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

// RBAC smoke test for an ArangoDB platform deployment.
//
// Run by arangosh without an initial connection:
//
//   arangosh --server.endpoint none --javascript.execute rbac-smoke.js
//
// With an administrative token it creates two databases and a user, and binds
// the user to a role, scoped to one of the databases. It then connects as that
// user and checks that the role and its scope are enforced by arangod: reads
// and writes in the scoped database work, creating a collection (not part of
// the role) and using the other database (not part of the scope) are refused.
//
// Configuration, all through the environment:
//
//   ARANGO_DEPLOYMENT_ENDPOINT  http(s)://host:port of the deployment. Set by
//                               the operator in every platform pod.
//   ARANGO_TOKEN                path of a file holding the administrative JWT.
//                               Set by the operator when an
//                               ArangoPermissionToken is attached to the pod.
//   RBAC_MANAGEMENT_ENDPOINT    base URL serving /_management/permissions.
//                               Defaults to ARANGO_DEPLOYMENT_ENDPOINT, which
//                               is the gateway in a platform deployment.
//   RBAC_ROLE                   role to bind. Defaults to
//                               managed:predefined:coredb-developer.
//   RBAC_READY_TIMEOUT          seconds to wait until the deployment accepts
//                               the administrative token and knows the role.
//                               Defaults to 120.
//   RBAC_PROPAGATION_TIMEOUT    seconds to wait until a new binding is
//                               effective. Defaults to 120.

const internal = require('internal');
const fs = require('fs');
const request = require('@arangodb/request');
const arangodb = require('@arangodb');
const db = arangodb.db;
const errors = arangodb.errors;

const requireEnv = (name) => {
  const value = process.env[name];
  if (typeof value !== 'string' || value === '') {
    throw new Error(`environment variable ${name} is not set`);
  }
  return value;
};

const stripSlashes = (url) => url.replace(/\/+$/, '');

const httpEndpoint = stripSlashes(requireEnv('ARANGO_DEPLOYMENT_ENDPOINT'));
const managementEndpoint = stripSlashes(
  process.env.RBAC_MANAGEMENT_ENDPOINT || httpEndpoint);
const adminToken = fs.read(requireEnv('ARANGO_TOKEN')).trim();
const role = process.env.RBAC_ROLE || 'managed:predefined:coredb-developer';
const readyTimeout = Number(process.env.RBAC_READY_TIMEOUT || 120);
const propagationTimeout = Number(process.env.RBAC_PROPAGATION_TIMEOUT || 120);

// arangosh connections use tcp:// and ssl://, the platform hands out URLs.
const shellEndpoint = httpEndpoint.
  replace(/^https:\/\//, 'ssl://').
  replace(/^http:\/\//, 'tcp://');

const unique = `${Date.now()}${Math.floor(Math.random() * 1000)}`;
const userName = `smoke-user-${unique}`;
const password = `Smoke-${internal.genRandomAlphaNumbers(24)}`;
const scopedDb = `smoke_scoped_${unique}`;
const otherDb = `smoke_other_${unique}`;
const collectionName = 'docs';

const step = (text) => print(`[rbac-smoke] ${text}`);

const assertTrue = (condition, message) => {
  if (!condition) {
    throw new Error(`assertion failed: ${message}`);
  }
};

const assertEqual = (expected, actual, message) => {
  assertTrue(expected === actual,
    `${message}: expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
};

// Requests with an explicit token. Administrative requests always go this way;
// the arangosh connection is reserved for the user under test.
const http = (token, method, url, body) => {
  const res = request({
    method,
    url,
    body,
    json: true,
    auth: token === undefined ? undefined : { bearer: token },
    timeout: 60
  });
  return { status: res.statusCode,
body: res.json === undefined ? res.body : res.json };
};

const admin = (method, url, body) => http(adminToken, method, url, body);

const adminExpect = (expected, method, url, body) => {
  const res = admin(method, url, body);
  assertTrue(expected.includes(res.status),
    `${method} ${url}: expected HTTP ${expected.join(' or ')}, got ${res.status}: ` +
    JSON.stringify(res.body));
  return res.body;
};

const dbUrl = (database, path) =>
  `${httpEndpoint}/_db/${encodeURIComponent(database)}${path}`;

const bindingUrl = () =>
  `${managementEndpoint}/_management/permissions/user/` +
  `${encodeURIComponent(userName)}/role/${encodeURIComponent(role)}`;

const isForbidden = (e) =>
  e.errorNum === errors.ERROR_FORBIDDEN.code || e.code === 403;

// A request that must be refused for lack of permission. Any other outcome,
// including a different error, fails the test.
const assertForbidden = (what, fn) => {
  let result;
  try {
    result = fn();
  } catch (e) {
    assertTrue(isForbidden(e), `${what}: expected a forbidden error, got ${e}`);
    step(`refused as expected: ${what}`);
    return;
  }
  throw new Error(`assertion failed: ${what} was permitted: ${JSON.stringify(result)}`);
};

const connectAsUser = (database) => {
  arango.reconnect(shellEndpoint, database, userName, password, false);
};

// A binding takes a moment to reach the authorization sidecar next to each
// arangod. Until then the user is refused, at the latest on its first read.
const waitForAccess = () => {
  const deadline = internal.time() + propagationTimeout;
  let lastError;
  while (internal.time() < deadline) {
    try {
      connectAsUser(scopedDb);
      db._collection(collectionName).count();
      return;
    } catch (e) {
      lastError = e;
      internal.sleep(2);
    }
  }
  throw new Error(`user ${userName} got no access to ${scopedDb} within ` +
    `${propagationTimeout}s after binding ${role}: ${lastError}`);
};

// The pod may start before the deployment can serve it: the token and the
// role are created by the operator when the charts are installed, and reach
// the authorization sidecar next to each arangod a little later. Requests are
// balanced over all coordinators, hence several successful rounds in a row.
const waitUntilReady = () => {
  const roundsNeeded = 6;
  const checks = [
    ['arangod accepts the administrative token',
      dbUrl('_system', '/_api/version')],
    [`the management API knows the role ${role}`,
      `${managementEndpoint}/_management/permissions/role/${encodeURIComponent(role)}`]
  ];
  const failure = () => {
    for (const [what, url] of checks) {
      let res;
      try {
        res = admin('GET', url);
      } catch (e) {
        return `${what}: ${e}`;
      }
      if (res.status !== 200) {
        return `${what}: HTTP ${res.status}: ${JSON.stringify(res.body)}`;
      }
    }
    return undefined;
  };

  const deadline = internal.time() + readyTimeout;
  let rounds = 0;
  let last;
  while (rounds < roundsNeeded) {
    const reason = failure();
    if (reason === undefined) {
      ++rounds;
      continue;
    }
    rounds = 0;
    if (reason !== last) {
      step(`not ready yet: ${reason}`);
      last = reason;
    }
    if (internal.time() >= deadline) {
      throw new Error(`deployment not ready within ${readyTimeout}s: ${reason}`);
    }
    internal.sleep(2);
  }
};

const setup = () => {
  step(`deployment ${httpEndpoint}, management API ${managementEndpoint}`);
  step('waiting until the deployment is ready for the test');
  waitUntilReady();

  for (const name of [scopedDb, otherDb]) {
    step(`creating database ${name} with collection ${collectionName}`);
    adminExpect([201], 'POST', dbUrl('_system', '/_api/database'), { name });
    adminExpect([200], 'POST', dbUrl(name, '/_api/collection'), { name: collectionName });
  }

  step(`creating user ${userName}`);
  adminExpect([201], 'POST', dbUrl('_system', '/_api/user'),
    { user: userName,
passwd: password });

  step(`binding ${role} to ${userName}, scoped to database ${scopedDb}`);
  adminExpect([200, 201], 'POST', bindingUrl(), {
    scope: {
      statements: [{
        effect: 'Allow',
        actions: ['*'],
        resources: [
          'db:apiversion:*',
          `db:database:${scopedDb}`,
          `db:collection:${scopedDb}:*`
        ]
      }]
    }
  });
};

const exercise = () => {
  step(`waiting until ${userName} can use ${scopedDb}`);
  waitForAccess();
  assertEqual(scopedDb, db._name(), 'connected database');

  step('writing and reading a document');
  const collection = db._collection(collectionName);
  const meta = collection.insert({ _key: 'smoke',
value: 42 });
  assertEqual('smoke', meta._key, 'key of the inserted document');
  assertEqual(42, collection.document('smoke').value, 'value read back');

  step('running an AQL query');
  const values = db._query('FOR d IN @@c FILTER d._key == @key RETURN d.value',
    { '@c': collectionName,
key: 'smoke' }).toArray();
  assertEqual(1, values.length, 'number of query results');
  assertEqual(42, values[0], 'query result');

  // coredb-developer may write data, but not create collections.
  assertForbidden(`creating a collection in ${scopedDb}`,
    () => db._create(`forbidden_${unique}`));

  // The binding's scope does not include the other database. Checked with a
  // plain request: arangosh reports a refused connection handshake as a generic
  // error, which would not tell a denial from any other failure.
  step(`reading from database ${otherDb}, which is out of scope`);
  const login = http(undefined, 'POST', `${httpEndpoint}/_open/auth`,
    { username: userName,
password });
  assertEqual(200, login.status, 'status of the login as the test user');
  const countUrl = dbUrl(otherDb, `/_api/collection/${collectionName}/count`);
  assertEqual(403, http(login.body.jwt, 'GET', countUrl).status,
    `status of a read in ${otherDb} as the test user`);
  assertEqual(200, admin('GET', countUrl).status,
    `status of the same read in ${otherDb} with the administrative token`);
};

// Best effort: a failure here must not hide the test's own outcome.
const cleanup = () => {
  const attempt = (what, fn) => {
    try {
      fn();
    } catch (e) {
      step(`cleanup: ${what} failed: ${e}`);
    }
  };
  step('cleaning up');
  attempt('removing the role binding', () => admin('DELETE', bindingUrl()));
  attempt('removing the user', () => admin('DELETE',
    dbUrl('_system', `/_api/user/${encodeURIComponent(userName)}`)));
  for (const name of [scopedDb, otherDb]) {
    attempt(`dropping database ${name}`, () => admin('DELETE',
      dbUrl('_system', `/_api/database/${encodeURIComponent(name)}`)));
  }
};

try {
  setup();
  exercise();
} catch (e) {
  // arangosh exits non-zero on an uncaught exception, but does not say why.
  step(`FAILED: ${e.stack || e}`);
  throw e;
} finally {
  cleanup();
}
step('PASSED');
