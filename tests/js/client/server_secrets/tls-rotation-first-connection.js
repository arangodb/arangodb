/*jshint globalstrict:false, strict:false */
/*global assertEqual */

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

const jsunity = require("jsunity");
const internal = require("internal");
const fs = require("fs");
const request = require("@arangodb/request");
const crypto = require("@arangodb/crypto");
const IM = global.instanceManager;

function runShell(command) {
  const output = fs.getTempFile();
  try {
    const rc = internal.executeExternalAndWait("sh", ["-c", `${command} > "${output}"`]);
    assertEqual(0, rc.exit, `command failed: ${command}`);
    return fs.readFileSync(output).toString().trim();
  } finally {
    fs.remove(output);
  }
}

function fingerprintOfFile(pemFile) {
  return runShell(`openssl x509 -in "${pemFile}" -noout -fingerprint -sha256`);
}

// Each call opens a new TLS connection.
function fingerprintServedBy(hostPort) {
  return runShell(`openssl s_client -connect ${hostPort} </dev/null 2>/dev/null` +
                  ` | openssl x509 -noout -fingerprint -sha256`);
}

function TLSRotationFirstConnection() {
  'use strict';

  const jwtSecret = fs.read(fs.join(process.env["jwt-secret-folder"], "secret1"));
  const jwt = crypto.jwtEncode(jwtSecret, {
    "server_id": "ABCD",
    "iss": "arangodb", "exp": Math.floor(Date.now() / 1000) + 3600
  }, 'HS256');
  const keyfileName = process.env["tls-keyfile"];
  const hostPort = IM.url.replace(/^[a-z]+:\/\//, '');
  const candidates = ["./etc/testing/server.pem", "./etc/testing/server2.pem"];

  return {
    testFirstConnectionAfterReloadGetsNewCertificate: function () {
      const before = fingerprintServedBy(hostPort);
      assertEqual(fingerprintOfFile(keyfileName), before);

      // Other tests in this suite also replace the keyfile, so pick
      // whichever certificate is not served now.
      const replacement = candidates.find((f) => fingerprintOfFile(f) !== before);
      const expected = fingerprintOfFile(replacement);
      fs.remove(keyfileName);
      fs.copyFile(replacement, keyfileName);

      const res = request.post({
        url: IM.url + "/_admin/server/tls",
        auth: { bearer: jwt }
      });
      assertEqual(200, res.statusCode);
      assertEqual(expected, fingerprintServedBy(hostPort),
                  `first connection after reload served the old certificate`);
    },
  };
}

const opensslCheck = internal.executeExternalAndWait(
  "sh", ["-c", "openssl version >/dev/null 2>&1"]);
if (opensslCheck.exit === 0) {
  jsunity.run(TLSRotationFirstConnection);
} else {
  console.warn('skipping test because the openssl is not found');
}

return jsunity.done();
