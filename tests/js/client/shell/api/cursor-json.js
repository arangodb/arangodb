/* jshint globalstrict:false, strict:false, maxlen: 200 */
/* global arango, assertTrue, assertFalse, assertEqual */

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2026 ArangoDB GmbH, Cologne, Germany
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

'use strict';

const jsunity = require('jsunity');
const db = require('@arangodb').db;
const api = '/_api/cursor/json';

function cursorJsonSuite() {
  return {
    testRejectsEmptyExecutionPlan: function () {
      const plan = db._createStatement({
        query: 'RETURN 1',
        options: {verbosePlans: true}
      }).explain().plan;
      assertTrue(Array.isArray(plan.nodes), plan);
      assertTrue(plan.nodes.length > 0, plan);

      // Verify that this endpoint accepts the generated plan before changing it.
      let response = arango.POST_RAW(api, {executionPlan: plan});
      assertEqual(201, response.code, response);
      assertFalse(response.parsedBody.error, response);
      assertEqual([1], response.parsedBody.result, response);
      assertFalse(response.parsedBody.hasMore, response);

      // Preserve the preparation metadata so only the empty node list is invalid.
      const emptyPlan = Object.assign({}, plan, {nodes: []});
      response = arango.POST_RAW(api, {executionPlan: emptyPlan});
      assertEqual(400, response.code, response);
      assertTrue(response.parsedBody.error, response);
      assertEqual(400, response.parsedBody.code, response);
      assertTrue(response.parsedBody.errorNum > 0, response);

      // A rejected plan must leave the server able to execute another query.
      response = arango.POST_RAW('/_api/cursor', {query: 'RETURN 1'});
      assertEqual(201, response.code, response);
      assertFalse(response.parsedBody.error, response);
      assertEqual([1], response.parsedBody.result, response);
      assertFalse(response.parsedBody.hasMore, response);
    }
  };
}

jsunity.run(cursorJsonSuite);
return jsunity.done();
