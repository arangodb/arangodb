/* jshint globalstrict:false, strict:false */
/* global print */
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

// Waits until an ArangoPermissionToken is Ready.
//
// A pod labelled permissions.arangodb.com/token is refused by the operator's
// admission webhook while its token is not Ready, so a test pod cannot wait
// for that itself. This script runs in a pod of its own, before the test pods
// are created, and asks the Kubernetes API with the pod's service account.
//
//   arangosh --server.endpoint none --javascript.execute wait-for-token.js
//
// Configuration, all through the environment:
//
//   TOKEN_NAME                 name of the ArangoPermissionToken
//   TOKEN_NAMESPACE            its namespace
//   TOKEN_TIMEOUT              seconds to wait. Defaults to 300.
//   KUBERNETES_SERVICE_HOST,
//   KUBERNETES_SERVICE_PORT    set by Kubernetes in every pod

const internal = require('internal');
const fs = require('fs');
const request = require('@arangodb/request');

const serviceAccountToken = '/var/run/secrets/kubernetes.io/serviceaccount/token';

const requireEnv = (name) => {
  const value = process.env[name];
  if (typeof value !== 'string' || value === '') {
    throw new Error(`environment variable ${name} is not set`);
  }
  return value;
};

const step = (text) => print(`[wait-for-token] ${text}`);

const name = requireEnv('TOKEN_NAME');
const namespace = requireEnv('TOKEN_NAMESPACE');
const timeout = Number(process.env.TOKEN_TIMEOUT || 300);
const host = requireEnv('KUBERNETES_SERVICE_HOST');
const port = requireEnv('KUBERNETES_SERVICE_PORT');
const url = `https://${host.includes(':') ? `[${host}]` : host}:${port}` +
  '/apis/permission.arangodb.com/v1alpha1' +
  `/namespaces/${encodeURIComponent(namespace)}` +
  `/arangopermissiontokens/${encodeURIComponent(name)}`;

// What keeps the token from being usable, or undefined if it is Ready.
const notReadyBecause = () => {
  let res;
  try {
    res = request({
      method: 'GET',
      url,
      json: true,
      // Read on every attempt: Kubernetes rotates the file.
      auth: { bearer: fs.read(serviceAccountToken).trim() },
      timeout: 30
    });
  } catch (e) {
    return `request failed: ${e}`;
  }
  if (res.statusCode !== 200) {
    return `HTTP ${res.statusCode}: ${res.body}`;
  }
  const conditions = ((res.json || {}).status || {}).conditions || [];
  if (conditions.some((c) => c.type === 'Ready' && c.status === 'True')) {
    return undefined;
  }
  const pending = conditions.filter((c) => c.status !== 'True').
    map((c) => `${c.type}: ${c.message || c.reason || c.status}`);
  return `not Ready (${pending.join('; ') || 'no conditions yet'})`;
};

const run = () => {
  step(`waiting up to ${timeout}s for ArangoPermissionToken ${namespace}/${name}`);
  const deadline = internal.time() + timeout;
  let last;
  for (;;) {
    const reason = notReadyBecause();
    if (reason === undefined) {
      step('token is Ready');
      return;
    }
    if (reason !== last) {
      step(reason);
      last = reason;
    }
    if (internal.time() >= deadline) {
      throw new Error(`ArangoPermissionToken ${namespace}/${name} not Ready ` +
        `within ${timeout}s: ${reason}`);
    }
    internal.sleep(2);
  }
};

try {
  run();
} catch (e) {
  // arangosh exits non-zero on an uncaught exception, but does not say why.
  step(`FAILED: ${e.stack || e}`);
  throw e;
}
