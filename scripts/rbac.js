/* Drive the RBAC sidecar's management API from arangosh.
 *
 * Start a cluster with `scripts/startLocalCluster.sh --rbac true -j <secret>`
 * and connect from the source directory, as superuser:
 *
 *   build/bin/arangosh --server.endpoint tcp://localhost:8530 \
 *                      --server.jwt-secret-keyfile cluster/jwt.secret
 *
 *   u = require("@arangodb/users");
 *   rbac = require("scripts/rbac.js");
 *   rbac.RBAC_PORT_BASE = 9107;     // only if startLocalCluster.sh was
 *                                   // started with -b 1000 to move ports up
 *
 * Under RBAC, arangod hands the request's JWT to the sidecar, so users must
 * authenticate with a token (rbac.userToken), never with a password. The
 * superuser token bypasses RBAC.
 *
 * An access check passes only if the role's policies AND the binding's scope
 * allow it. Convention: the policy restricts actions (wildcard resources), the
 * scope restricts resources (wildcard actions).
 *
 * Example: alice may read and write data in database "shop", nothing else.
 *
 *   u.save("alice", "");            // optional: the sidecar goes by the token's name
 *   db._createDatabase("shop");
 *   rbac.setPolicy("data-rw", [
 *     rbac.allow("db:UseApiVersion", "*"),
 *     rbac.allow(["db:Read", "db:WriteData"], rbac.ALL_RESOURCES)]);
 *   rbac.setRole("developer", ["data-rw"]);
 *   rbac.bind("alice", "developer", rbac.databaseScope("shop"));
 *   rbac.refresh();
 *   rbac.evaluate("alice", "db:WriteData", "db:collection:shop:orders"); // "Allow"
 *   rbac.evaluate("alice", "db:Drop", "db:database:shop");              // "Deny"
 *   rbac.userToken("alice");
 *
 * then, in a second shell:
 *   build/bin/arangosh --server.endpoint tcp://localhost:8530 \
 *                      --server.database shop --server.jwt-token <token>
 *
 * Changes take up to ~30s to reach the sidecar's evaluator, plus arangod's
 * own RBAC cache (--server.rbac-cache-item-lifetime, default 60s). The cache
 * keeps denials too: a request made before a grant reached the sidecar locks
 * the user out for up to 60s. Poll rbac.evaluate until it answers "Allow"
 * before acting as the user.
 *
 * Actions are listed in arangod/Auth/Rbac/Actions.h. Resources look like
 * db:database:<db>, db:collection:<db>:<coll>, db:view:<db>:<view>,
 * db:analyzer:<db>:<name>, db:graph:<db>:<name>. Admin actions have no
 * resource; only "*" matches them.
 */
'use strict';

const internal = require('internal');
const crypto = require('@arangodb/crypto');
const fs = require('fs');

exports.RBAC_PORT_BASE = 8107;
exports.JWT_SECRET_FILE = 'cluster/jwt.secret';

exports.ALL_RESOURCES = [
  'db:database:*',
  'db:collection:*:*',
  'db:view:*:*',
  'db:analyzer:*:*',
  'db:graph:*:*',
];

function asArray(x) {
  return Array.isArray(x) ? x : [x];
}

function token(claims) {
  const secret = fs.read(exports.JWT_SECRET_FILE).trim();
  return crypto.jwtEncode(secret, Object.assign({iss: 'arangodb'}, claims),
                          'HS256');
}

function request(method, path, body) {
  const url = `http://127.0.0.1:${exports.RBAC_PORT_BASE + 1}${path}`;
  const res = internal.download(
      url, body === undefined ? undefined : JSON.stringify(body), {
        method,
        returnBodyOnError: true,
        headers: {
          'authorization': 'bearer ' + token({server_id: 'rbac.js'}),
          'content-type': 'application/json',
        },
      });
  let parsed = res.body;
  try {
    parsed = res.body ? JSON.parse(res.body) : {};
  } catch (e) {
    // keep the raw body for the error message
  }
  return {code: res.code, body: parsed};
}

function call(method, path, body) {
  const res = request(method, path, body);
  if (res.code < 200 || res.code > 299) {
    throw new Error(`${method} ${path}: HTTP ${res.code} ` +
                    JSON.stringify(res.body));
  }
  return res.body;
}

const MGMT = '/_management/permissions';
const enc = encodeURIComponent;

// The API separates create (POST) from replace (PUT); these helpers do
// whichever applies, so they can be re-run while experimenting.
function upsert(path, exists, body) {
  return call(exists ? 'PUT' : 'POST', path, body);
}

exports.allow = function (actions, resources) {
  return {effect: 'Allow', actions: asArray(actions),
          resources: asArray(resources)};
};

exports.deny = function (actions, resources) {
  return {effect: 'Deny', actions: asArray(actions),
          resources: asArray(resources)};
};

// A scope confining a binding to one database. _system has to be in scope:
// arangosh's connect handshake is checked against db:database:_system.
exports.databaseScope = function (database) {
  return [exports.allow('*', [
    'db:apiversion:*',
    'db:database:_system',
    `db:database:${database}`,
    `db:collection:${database}:*`,
    `db:view:${database}:*`,
    `db:analyzer:${database}:*`,
    `db:graph:${database}:*`,
  ])];
};

exports.policies = function () {
  return call('GET', `${MGMT}/policy`);
};

exports.policy = function (name) {
  return call('GET', `${MGMT}/policy/${enc(name)}`);
};

exports.setPolicy = function (name, statements) {
  const path = `${MGMT}/policy/${enc(name)}`;
  return upsert(path, request('GET', path).code === 200,
                {item: {statements}});
};

exports.dropPolicy = function (name) {
  return call('DELETE', `${MGMT}/policy/${enc(name)}`);
};

exports.roles = function () {
  return call('GET', `${MGMT}/role`);
};

exports.role = function (name) {
  return call('GET', `${MGMT}/role/${enc(name)}`);
};

exports.setRole = function (name, policies) {
  const path = `${MGMT}/role/${enc(name)}`;
  return upsert(path, request('GET', path).code === 200,
                {item: {policies: asArray(policies)}});
};

exports.dropRole = function (name) {
  return call('DELETE', `${MGMT}/role/${enc(name)}`);
};

exports.bindings = function (user) {
  return call('GET', `${MGMT}/user/${enc(user)}/role`);
};

// A binding without a scope grants nothing.
exports.bind = function (user, role, scope) {
  const path = `${MGMT}/user/${enc(user)}/role/${enc(role)}`;
  const bound = exports.bindings(user).bindings.some(
      (b) => b.role === role);
  return upsert(path, bound, {scope: {statements: scope}});
};

exports.unbind = function (user, role) {
  return call('DELETE', `${MGMT}/user/${enc(user)}/role/${enc(role)}`);
};

exports.refresh = function () {
  return call('POST', `${MGMT}/refresh`, {});
};

// What the sidecar decides right now; arangod may still serve a cached answer.
exports.evaluate = function (user, action, resource) {
  const res = call('POST', '/_integration/authorization/v1/evaluate',
                   {user, action, resource});
  // protojson omits default values, and Deny is the default.
  return res.effect || 'Deny';
};

exports.userToken = function (user) {
  return token({preferred_username: user});
};
