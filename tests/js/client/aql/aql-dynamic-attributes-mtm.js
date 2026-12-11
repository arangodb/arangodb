/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertEqual, arango */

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

var jsunity = require("jsunity");
const db = require('internal').db;
const executeJson =  require("@arangodb/aql-helper").executeJson;

////////////////////////////////////////////////////////////////////////////////
/// @brief test suite
////////////////////////////////////////////////////////////////////////////////

function ahuacatlDynamicAttributesTestSuite () {
  return {

////////////////////////////////////////////////////////////////////////////////
/// @brief test dynamic explain
////////////////////////////////////////////////////////////////////////////////

    testDynamicExplain : function () {
      var expected = [ ];
      for (var i = 1; i <= 100; ++i) {
        var doc = { };
        if (i < 50) {
          doc["whatever" + i] = i;
        }
        else {
          doc[i + "something-completely-different"] = i * 2;
        }
        expected.push(doc);
      }
      let query = "FOR i IN 1..100 RETURN { [ i < 50 ? CONCAT('whatever', i) : CONCAT(i, 'something-completely-different') ] : i < 50 ? i : i * 2 }";
      let stmt = db._createStatement({query, bindVars: null, options: { verbosePlans: true }});

      var plan = stmt.explain().plan;
      var actual = executeJson(plan).json;

      assertEqual(expected, actual);
    }

  };
}

////////////////////////////////////////////////////////////////////////////////
/// @brief executes the test suite
////////////////////////////////////////////////////////////////////////////////

jsunity.run(ahuacatlDynamicAttributesTestSuite);

return jsunity.done();

