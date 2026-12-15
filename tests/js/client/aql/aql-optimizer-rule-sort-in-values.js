/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertEqual, assertNotEqual, assertTrue */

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

const jsunity = require("jsunity");
const db = require('internal').db;

function optimizerRuleTestSuite () {
  const ruleName = "sort-in-values";

  // various choices to control the optimizer: 
  const paramNone     = { optimizer: { rules: [ "-all" ] } };

  return {

////////////////////////////////////////////////////////////////////////////////
/// @brief test that rule has no effect when explicitly disabled
////////////////////////////////////////////////////////////////////////////////

    testRuleDisabled : function () {
      const queries = [
        "LET values = NOOPT(SPLIT('foo,bar,foobar,qux', ',')) FOR i IN [ { a: 'foo' }, { a: 'bar' }, { a: 'baz' } ] FILTER i.a IN values RETURN i",
        "LET values = NOOPT(SPLIT('foo,bar,foobar,qux', ',')) FOR i IN [ { a: 'foo' }, { a: 'bar' }, { a: 'baz' } ] FILTER i.a NOT IN values RETURN i",
        "LET values = NOOPT(SPLIT('foo,bar,foobar,qux', ',')) FOR i IN [ { a: 'foo' }, { a: 'bar' }, { a: 'baz' } ] FILTER LENGTH(i.a) >= 3 FILTER i.a IN values RETURN i",
        "LET values = NOOPT(RANGE(1, 100)) FOR i IN 1..100 FILTER i IN values RETURN i", 
        "LET values = NOOPT([ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 ]) FOR i IN 1..100 FILTER i IN values RETURN i" 
      ];

      queries.forEach(function(query) {
        let result = db._createStatement({query, options: paramNone}).explain();
        assertEqual([ ], result.plan.rules);
      });
    },

    testAvoidDuplicateSortWithSorted : function () {
      let query = "LET values = SORTED(1..100) FOR j IN 1..100 FILTER j IN values RETURN j";

      let plan = db._createStatement({query, options: {optimizer: {rules: ["-move-filters-into-enumerate"] } } }).explain().plan;
      // rule should not kick in, as input is already sorted
      assertEqual(-1, plan.rules.indexOf(ruleName), plan.rules);

      let nodes = plan.nodes;
      assertEqual("SingletonNode", nodes[0].type);
      assertEqual("CalculationNode", nodes[1].type);
      assertEqual("function call", nodes[1].expression.type);
      assertEqual("SORTED", nodes[1].expression.name);
      assertEqual(1, nodes[1].expression.subNodes.length);
      assertEqual("array", nodes[1].expression.subNodes[0].type);
      assertEqual(1, nodes[1].expression.subNodes[0].subNodes.length);
      assertEqual("range", nodes[1].expression.subNodes[0].subNodes[0].type);
      
      let outVariableOfSort = nodes[1].outVariable.id;

      assertEqual("CalculationNode", nodes[4].type);
      assertEqual("compare in", nodes[4].expression.type);
      assertTrue(nodes[4].expression.sorted);
      assertEqual("reference", nodes[4].expression.subNodes[0].type);
      assertEqual("j", nodes[4].expression.subNodes[0].name);
      assertEqual("reference", nodes[4].expression.subNodes[1].type);
      assertEqual(outVariableOfSort, nodes[4].expression.subNodes[1].id);
    },
    
    testAvoidDuplicateSortWithSortedUnique : function () {
      let query = "LET values = SORTED_UNIQUE(1..100) FOR j IN 1..100 FILTER j IN values RETURN j";

      let plan = db._createStatement({query, options: {optimizer: {rules: ["-move-filters-into-enumerate"] } } }).explain().plan;
      // rule should not kick in, as input is already sorted
      assertEqual(-1, plan.rules.indexOf(ruleName), plan.rules);

      let nodes = plan.nodes;
      assertEqual("SingletonNode", nodes[0].type);
      assertEqual("CalculationNode", nodes[1].type);
      assertEqual("function call", nodes[1].expression.type);
      assertEqual("SORTED_UNIQUE", nodes[1].expression.name);
      assertEqual("array", nodes[1].expression.subNodes[0].type);
      assertEqual(1, nodes[1].expression.subNodes[0].subNodes.length);
      assertEqual("range", nodes[1].expression.subNodes[0].subNodes[0].type);
      
      let outVariableOfSort = nodes[1].outVariable.id;

      assertEqual("CalculationNode", nodes[4].type);
      assertEqual("compare in", nodes[4].expression.type);
      assertTrue(nodes[4].expression.sorted);
      assertEqual("reference", nodes[4].expression.subNodes[0].type);
      assertEqual("j", nodes[4].expression.subNodes[0].name);
      assertEqual("reference", nodes[4].expression.subNodes[1].type);
      assertEqual(outVariableOfSort, nodes[4].expression.subNodes[1].id);
    },

    testMovingOutOfLoops : function () {
      let query = "LET values = (FOR i IN 1..10000 RETURN i) FOR j IN 1..100 FILTER j IN values RETURN j";

      let plan = db._createStatement({query, options: {optimizer: {rules: ["-move-filters-into-enumerate"] } } }).explain().plan;
      // rule should kick in, but the SORTED_UNIQUE calculation is expensive
      // and should not be moved into the loop
      assertNotEqual(-1, plan.rules.indexOf(ruleName), plan.rules);

      let nodes = plan.nodes;
      assertEqual("SingletonNode", nodes[0].type);

      // ignore the entire subquery contents
      assertEqual("SubqueryStartNode", nodes[1].type);
      assertEqual("SubqueryEndNode", nodes[4].type);

      assertEqual("CalculationNode", nodes[5].type);
      assertEqual("function call", nodes[5].expression.type);
      assertEqual("SORTED_UNIQUE", nodes[5].expression.name);
      let outVariableOfSort = nodes[5].outVariable.id;

      assertEqual("CalculationNode", nodes[8].type);
      assertEqual("compare in", nodes[8].expression.type);
      assertTrue(nodes[8].expression.sorted);
      assertEqual("reference", nodes[8].expression.subNodes[0].type);
      assertEqual("j", nodes[8].expression.subNodes[0].name);
      assertEqual("reference", nodes[8].expression.subNodes[1].type);
      assertEqual(outVariableOfSort, nodes[8].expression.subNodes[1].id);
    },

  };
}

jsunity.run(optimizerRuleTestSuite);

return jsunity.done();
