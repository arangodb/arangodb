/*jshint globalstrict:false, strict:false */
/*global arango, assertEqual, assertTrue */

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

const jsunity = require('jsunity');
const db = require('@arangodb').db;
const IM = global.instanceManager;

// The failure point makes the HTTP/1 parser read each request 5 bytes at a
// time. Every test checks that one part of the request survives that.
function HttpSmallChunksSuite() {
  'use strict';
  const cn = 'UnitTestsSmallChunks';

  return {
    setUpAll: function () {
      db._create(cn);
      IM.debugSetFailAt("HttpCommTask<T>::readCallback_in_small_chunks");
    },

    tearDownAll: function () {
      IM.debugClearFailAt();
      db._drop(cn);
    },

    testPath: function () {
      const res = arango.GET_RAW(`/_api/collection/${cn}/properties`);
      assertEqual(200, res.code, res);
      assertEqual(cn, res.parsedBody.name);
    },

    testQueryString: function () {
      const res = arango.GET_RAW('/_api/version?details=true');
      assertEqual(200, res.code, res);
      assertTrue(res.parsedBody.hasOwnProperty('details'), res);
    },

    testHeader: function () {
      let res = arango.GET_RAW('/_api/version', {'x-arango-async': 'store'});
      assertEqual(202, res.code, res);
      const jobId = res.headers['x-arango-async-id'];
      assertTrue(jobId !== undefined, res);

      let tries = 0;
      do {
        require('internal').wait(0.1);
        res = arango.PUT_RAW(`/_api/job/${jobId}`, '');
        assertTrue(++tries < 300, "async job did not finish");
      } while (res.code === 204);
      assertEqual(200, res.code, res);
      assertEqual('arango', res.parsedBody.server);
    },

    testBody: function () {
      const value = 'x'.repeat(1000);
      const res = arango.POST_RAW('/_api/cursor',
        {query: 'RETURN @value', bindVars: {value}});
      assertEqual(201, res.code, res);
      assertEqual([value], res.parsedBody.result);
    },

    testUnknownPath: function () {
      const res = arango.GET_RAW('/_not-there');
      assertEqual(404, res.code, res);
    },
  };
}

// the failure point is only in the HTTP/1 code path
if (arango.protocol() === 'http') {
  jsunity.run(HttpSmallChunksSuite);
}
return jsunity.done();
