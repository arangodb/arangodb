/*jshint globalstrict:false, strict:false */
/* global getOptions, arango */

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

if (getOptions === true) {
  return {
    'server.authentication': 'true',
    'server.jwt-secret': 'ThisIsAThirtyTwoByteJwtSecret123',
    'http.handle-content-encoding-for-unauthenticated-requests': 'false',
  };
}
const jsunity = require('jsunity');
const {assertEqual, assertTrue, assertFalse, assertNotEqual, assertMatch} = jsunity.jsUnity.assertions;
const internal = require('internal');
const fs = require("fs");
const db = require('@arangodb').db;
let IM = global.instanceManager;

const jwtRoot = () => {
  const jwtSecret = 'ThisIsAThirtyTwoByteJwtSecret123';
  return crypto.jwtEncode(jwtSecret, {
        "preferred_username": "root",
        "iss": "arangodb",
        "exp": Math.floor(Date.now() / 1000) + 3600
      }, 'HS256');
};

function HandleContentEncodingSuite() {
  return {
    testPublicAPIWhenUnauthorized: function() {
      // send an unauthenticated request to a public API,
      // using the Content-Encoding/Transfer-Encoding: gzip/deflate headers
      // this is supposed to fail
      const headers = [
        {"Content-Encoding": "gzip"},
        {"Content-Encoding": "deflate"},
        {"Content-Encoding": "piffpaff"},
      ];
      headers.forEach((h) => {
        let res = arango.POST_RAW("/_open/auth", "piff",
          Object.assign({"Authorization": "bearer not-a-real-token"}, h));
        assertEqual(400, res.code, res);
        assertMatch(/handling Content-Encoding.*turned off.*unauthenticated requests/, res.parsedBody.errorMessage);
      });
    },
    
    testPublicAPIWhenAuthorized: function() {
      // send an authenticated request to a public API,
      // using the Content-Encoding/Transfer-Encoding: gzip/deflate headers
      const headers = [
        {"Content-Encoding": "gzip"},
        {"Content-Encoding": "deflate"},
      ];
      headers.forEach((h) => {
        let res = arango.POST_RAW("/_open/auth", "piff", h);
        // this is still supposed to fail, because we are not sending any
        // valid content
        assertEqual(400, res.code, res);
        assertMatch(new RegExp(`a decoding error occurred while handling Content-Encoding: ${h["Content-Encoding"]}`), res.parsedBody.errorMessage);
      });
    },
    
    testPrivateAPIWhenAuthorized: function() {
      // send an authenticated request to a private API,
      // using the Content-Encoding/Transfer-Encoding: gzip/deflate headers
      const headers = [
        {"Content-Encoding": "gzip"},
        {"Content-Encoding": "deflate"},
      ];
      headers.forEach((h) => {
        let res = arango.POST_RAW("/_api/version", "piff", h);
        // this is still supposed to fail, because we are not sending any
        // valid content
        assertEqual(400, res.code, res);
        assertMatch(new RegExp(`decoding error occurred while handling Content-Encoding: ${h["Content-Encoding"]}`), res.parsedBody.errorMessage);
      });
    },

    testPrivateAPISendGzipData: function() {
      const cn = "UnitTestsContentEncoding";
      const compressedFile = fs.makeAbsolute(fs.join(internal.pathForTesting('common'), 'test-data', 'import', 'import-4.json.gz'));
      const expected = JSON.parse(fs.readGzip(compressedFile).toString());
      db._drop(cn);
      db._create(cn);
      try {
        const res = arango.POST_RAW("/_api/document/" + cn,
          fs.readFileSync(compressedFile),
          {"content-encoding": "gzip", "content-type": "application/json"});
        if (res.code === 202) {
          const stored = db._query(
            "FOR d IN @@c SORT d.id RETURN UNSET(d, '_key', '_id', '_rev')", {"@c": cn}).toArray();
          assertEqual(expected, stored);
        } else {
          assertEqual(400, res.code, res);
          let count = 0;
          ['support for handling Content-Encoding headers is turned off for unauthenticated requests',
           'decoding error occurred while handling Content-Encoding'].forEach(msg => {
             if (res.parsedBody.errorMessage.search(msg) >= 0) {
               count += 1;
             }
           });
          assertTrue(count > 0, `error message not one of the wanted: ${JSON.stringify(res)}`);
        }
      } finally {
        db._drop(cn);
      }
    },

  };
}

jsunity.run(HandleContentEncodingSuite);
return jsunity.done();
