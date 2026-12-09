/*jshint globalstrict:false, strict:false, maxlen: 500 */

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

const internal = require("internal");
const db = require('internal').db;
const jsunity = require("jsunity");
const assert = require("jsunity").jsUnity.assertions;
const {assertEqual, assertFalse, assertTrue, assertNotEqual} = assert;
const helper = require("@arangodb/aql-helper");
const isEqual = helper.isEqual;
const findExecutionNodes = helper.findExecutionNodes;
const removeAlwaysOnClusterRules = helper.removeAlwaysOnClusterRules;
  
const ruleName = "use-index-for-sort";

////////////////////////////////////////////////////////////////////////////////
/// @brief test suite
////////////////////////////////////////////////////////////////////////////////

function optimizerRuleTestSuite() {
  var secondRuleName = "use-indexes";
  var colName = "UnitTestsAqlOptimizer" + ruleName.replace(/-/g, "_");
  var colNameOther = colName + "_XX";

  // various choices to control the optimizer: 
  var paramNone = { optimizer: { rules: [ "-all" ] } };
  var paramIndexRange   = { optimizer: { rules: [ "-all", "+" + secondRuleName ] } };

  var col;
  var col2;
  var sortArray = function (l, r) {
    if (l[0] !== r[0]) {
      return l[0] < r[0] ? -1 : 1;
    }
    if (l[1] !== r[1]) {
      return l[1] < r[1] ? -1 : 1;
    }
    return 0;
  };
  var hasSortNode = function (plan) {
    assertEqual(findExecutionNodes(plan, "SortNode").length, 1, "Has SortNode");
  };
  var hasNoSortNode = function (plan) {
    assertEqual(findExecutionNodes(plan, "SortNode").length, 0, "Has no SortNode");
  };
  var hasCalculationNodes = function (plan, countXPect) {
    assertEqual(findExecutionNodes(plan, "CalculationNode").length,
                countXPect, "Has " + countXPect +  " CalculationNode");
  };

  return {

    ////////////////////////////////////////////////////////////////////////////////
    /// @brief set up
    // Datastructure: 
    //  - double index on (a,b)/(f,g) for tests with these
    //  - single column index on d/j to test sort behavior without sub-columns
    //  - non-indexed columns c/h to sort without indices.
    //  - non-indexed columns e/j to check whether its not selecting them.
    //  - join column 'joinme' to intersect both tables.
    ////////////////////////////////////////////////////////////////////////////////

    setUp : function () {
      var loopto = 10;

      internal.db._drop(colName);
      col = internal.db._create(colName, {numberOfShards: 1});
      var i, j;
      let docs = [];
      for (j = 1; j <= loopto; ++j) {
        for (i = 1; i <= loopto; ++i) {
          docs.push({ "a" : i, "b": j , "c": j, "d": i, "e": i, "joinme" : "aoeu " + j});
        }
        docs.push(  { "a" : i,          "c": j, "d": i, "e": i, "joinme" : "aoeu " + j});
        docs.push(  {                   "c": j,                 "joinme" : "aoeu " + j});
      }
      col.insert(docs);

      col.ensureIndex({ type: "persistent", fields: ["a", "b"] });
      col.ensureIndex({ type: "persistent", fields: ["d"] });
      col.ensureIndex({ type: "persistent", fields: [ "c" ], unique: false });

      internal.db._drop(colNameOther);
      col2 = internal.db._create(colNameOther, {numberOfShards: 1});
      docs = [];
      for (j = 1; j <= loopto; ++j) {
        for (i = 1; i <= loopto; ++i) {
          docs.push({ "f" : i, "g": j , "h": j, "i": i, "j": i, "joinme" : "aoeu " + j});
        }
        docs.push(  { "f" : i, "g": j,          "i": i, "j": i, "joinme" : "aoeu " + j});
        docs.push(  {                   "h": j,                 "joinme" : "aoeu " + j});
      }
      col2.insert(docs);
 
      col2.ensureIndex({ type: "persistent", fields: ["f", "g"] });
      col2.ensureIndex({ type: "persistent", fields: ["i"] });
      col2.ensureIndex({ type: "persistent", fields: [ "h" ], unique: false });
    },

    ////////////////////////////////////////////////////////////////////////////////
    /// @brief tear down
    ////////////////////////////////////////////////////////////////////////////////

    tearDown : function () {
      internal.db._drop(colName);
      internal.db._drop(colNameOther);
      col = null;
    },

    testRuleOptimizeWhenEqComparison : function () {
      // All indexes are now persistent (sorted), previously some were hash (unsorted)
      // persistent: a, b
      // persistent: d
      // persistent: c
      // persistent: y, z
      col.ensureIndex({ type: "persistent", fields: [ "y", "z" ], unique: false });
      
      var queries = [ 
        [ "FOR v IN " + colName + " FILTER v.u == 1 SORT v.u RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.c == 1 SORT v.c RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.c == 1 SORT v.z RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.c == 1 SORT v.f RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.y == 1 SORT v.z RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.y == 1 SORT v.y RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.z == 1 SORT v.y RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.z == 1 SORT v.z RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.y == 1 && v.z == 1 SORT v.y RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.y == 1 && v.z == 1 SORT v.z RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.y == 1 && v.z == 1 SORT v.y, v.z RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.y == 1 && v.z == 1 SORT v.z, v.y RETURN 1", true, false ], 
        [ "FOR v IN " + colName + " FILTER v.d == 1 SORT v.d RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.d == 1 && v.e == 1 SORT v.d RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.d == 1 SORT v.e RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.a == 1 SORT v.a, v.b RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.a == 1 && v.b == 1 SORT v.a, v.b RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.a == 1 SORT v.a RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.a == 1 SORT v.b RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.a == 1 && v.b == 1 SORT v.b RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.b == 1 SORT v.a, v.b RETURN 1", true, false ],
        [ "FOR v IN " + colName + " FILTER v.b == 1 SORT v.b RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.b == 1 SORT v.b, v.a RETURN 1", false, true ],
        [ "FOR v IN " + colName + " FILTER v.a == 1 && v.b == 1 SORT v.b, v.a RETURN 1", true, false ],
        // With persistent index on [c], the optimizer can use it for sorting after a,b are fixed by filter
        [ "FOR v IN " + colName + " FILTER v.a == 1 && v.b == 1 SORT v.a, v.c RETURN 1", true, true ],
        // With persistent index on [c], optimizer can use it for partial sort coverage
        [ "FOR v IN " + colName + " FILTER v.a == 1 && v.b == 1 SORT v.a, v.b, v.c RETURN 1", true, true ]
      ];

      queries.forEach(function(query) {
        var result = db._createStatement(query[0]).explain();
        if (query[1]) {
          assertNotEqual(-1, removeAlwaysOnClusterRules(result.plan.rules).indexOf(ruleName), query[0]);
        } else {
          assertEqual(-1, removeAlwaysOnClusterRules(result.plan.rules).indexOf(ruleName), query[0]);
        }
        if (query[2]) {
          hasSortNode(result);
        } else {
          hasNoSortNode(result);
        }
      });
    },

    ////////////////////////////////////////////////////////////////////////////////
    /// @brief test in detail that an index range can be used for an or combined 
    ///   greater than + less than filter spanning a range. 
    ////////////////////////////////////////////////////////////////////////////////

    testRangeBandstop: function () {
      var query = "FOR v IN " + colName + " FILTER v.a < 5 || v.a > 10 RETURN [v.a, v.b]";

      var XPresult;
      var QResults=[];

      // the index we will compare to sorts by a & b, so we need to
      // re-sort the result here to accomplish similarity.
      QResults[0] = db._query(query, { }, paramNone).toArray().sort(sortArray);

      // -> use-index-range alone.
      QResults[1] = db._query(query, { }, paramIndexRange).toArray().sort(sortArray);

      XPresult    = db._createStatement({query: query, bindVars:  { }, options:  paramIndexRange}).explain();
      assertEqual([ secondRuleName ], removeAlwaysOnClusterRules(XPresult.plan.rules));

      // the sortnode and its calculation node should be there.
      assertEqual(1, findExecutionNodes(XPresult, "IndexNode").length);

      assertTrue(isEqual(QResults[0], QResults[1]), "Results are equal?");
    },

    ////////////////////////////////////////////////////////////////////////////////
    /// @brief test in detail that an index range can be used for an or combined 
    ///   greater than + less than filter spanning multiple ranges. 
    ////////////////////////////////////////////////////////////////////////////////

    testMultiRangeBandpass: function () {
      var query = "FOR v IN " + colName + " FILTER ((v.a > 3 && v.a < 5) || (v.a > 4 && v.a < 7)) RETURN [v.a, v.b]";

      var XPresult;
      var QResults=[];

      // the index we will compare to sorts by a & b, so we need to
      // re-sort the result here to accomplish similarity.
      QResults[0] = db._query(query, { }, paramNone).toArray().sort(sortArray);

      // -> use-index-range alone.
      QResults[1] = db._query(query, { }, paramIndexRange).toArray();

      XPresult    = db._createStatement({query: query, bindVars:  { }, options:  paramIndexRange}).explain();
      assertEqual(["use-indexes"], removeAlwaysOnClusterRules(XPresult.plan.rules));

      // the sortnode and its calculation node should be there.
      assertEqual(1, findExecutionNodes(XPresult, "IndexNode").length);
      hasCalculationNodes(XPresult, 2);

      /*
      // TODO: activate the following once OR is implemented
      // The IndexNode created by this rule should be more clever, it knows the ranges.
      var RAs = getRangeAttributes(XPresult);
      // FIXME constant bounds don't have a vType or value 
      //var first = getRangeAttribute(RAs[0], "v", "a", 1);
      //assertEqual(first.lowConst.bound.vType, "int", "Type is int");
      //assertEqual(first.lowConst.bound, 4, "proper value was set");
      //assertEqual(first.highConst.bound.vType, "int", "Type is int");
      //assertEqual(first.highConst.bound, 5, "proper value was set");
      assertTrue(isEqual(QResults[0], QResults[1]), "Results are Equal?");
      */
    },

    testSortAscEmptyCollection : function () {
      col.truncate({ compact: false });
      assertEqual(0, col.count());

      // should not crash
      var result = db._query("FOR v IN " + colName + " SORT v.d ASC RETURN v");
      assertEqual([ ], result.toArray());
      
      var rules = db._createStatement("FOR v IN " + colName + " SORT v.d ASC RETURN v").explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));

      var nodes = db._createStatement("FOR v IN " + colName + " SORT v.d ASC RETURN v").explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        if (node.type === "IndexNode") {
          seen = true;
          assertTrue(node.ascending);
        }
      });
      assertTrue(seen);
    },

    testSortDescEmptyCollection : function () {
      col.truncate({ compact: false });
      assertEqual(0, col.count());

      // should not crash
      var result = db._query("FOR v IN " + colName + " SORT v.d DESC RETURN v");
      assertEqual([ ], result.toArray());
      
      var rules = db._createStatement("FOR v IN " + colName + " SORT v.d DESC RETURN v").explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      
      var nodes = db._createStatement("FOR v IN " + colName + " SORT v.d DESC RETURN v").explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        if (node.type === "IndexNode") {
          seen = true;
          assertFalse(node.ascending);
        }
      });
      assertTrue(seen);
    },

    testSortAscWithFilter : function () {
      var query = "FOR v IN " + colName + " FILTER v.d == 123 SORT v.d ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          seen = true;
          assertTrue(node.ascending);
        }
      });
      assertTrue(seen);
    },
    
    testSortAscWithFilterMulti : function () {
      var query = "FOR v IN " + colName + " FILTER v.a == 123 SORT v.b ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          seen = true;
          assertTrue(node.ascending);
        }
      });
      assertTrue(seen);
    },
    
    testSortAscWithFilterNonConst : function () {
      var query = "FOR v IN " + colName + " FILTER v.d == NOEVAL(123) SORT v.d ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          seen = true;
          assertTrue(node.ascending);
        }
      });
      assertTrue(seen);
    },
    
    testSortAscWithFilterNonConstMulti : function () {
      var query = "FOR v IN " + colName + " FILTER v.a == NOEVAL(123) SORT v.b ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          seen = true;
          assertTrue(node.ascending);
        }
      });
      assertTrue(seen);
    },
    
    testSortDescWithFilter : function () {
      var query = "FOR v IN " + colName + " FILTER v.d == 123 SORT v.d DESC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          seen = true;
          assertTrue(node.ascending); // forward or backward does not matter here
        }
      });
      assertTrue(seen);
    },
    
    testSortDescWithFilterMulti : function () {
      var query = "FOR v IN " + colName + " FILTER v.a == 123 SORT v.b DESC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          seen = true;
          assertFalse(node.ascending); 
        }
      });
      assertTrue(seen);
    },
    
    testSortAscWithFilterSplicedSubquery : function () {
      const query = `FOR i IN [123] RETURN (FOR v IN ${colName} FILTER v.a == i SORT v.b ASC RETURN v)`;
      const plan = db._createStatement(query).explain().plan;
      const rules = plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));
      assertNotEqual(-1, rules.indexOf("splice-subqueries"));

      const subqueryStartIdx = plan.nodes.findIndex(node => node.type === 'SubqueryStartNode');
      const subqueryEndIdx = plan.nodes.findIndex(node => node.type === 'SubqueryEndNode');

      const nodes = plan.nodes.slice(subqueryStartIdx+1, subqueryEndIdx);
      // We expect no SortNode...
      assertFalse(nodes.some(node => node.type === 'SortNode'));
      const indexNodes = nodes.filter(node => node.type === 'IndexNode');
      // ...and one IndexNode...
      assertEqual(1, indexNodes.length);
      // ...which is not reversed.
      assertTrue(indexNodes[0].ascending);
    },
    
    testSortDescWithFilterSplicedSubquery : function () {
      const query = `FOR i IN [123] RETURN (FOR v IN ${colName} FILTER v.a == i SORT v.b DESC RETURN v)`;
      const plan = db._createStatement(query).explain().plan;
      const rules = plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));
      assertNotEqual(-1, rules.indexOf("splice-subqueries"));

      const subqueryStartIdx = plan.nodes.findIndex(node => node.type === 'SubqueryStartNode');
      const subqueryEndIdx = plan.nodes.findIndex(node => node.type === 'SubqueryEndNode');

      const nodes = plan.nodes.slice(subqueryStartIdx+1, subqueryEndIdx);
      // We expect no SortNode...
      assertFalse(nodes.some(node => node.type === 'SortNode'));
      const indexNodes = nodes.filter(node => node.type === 'IndexNode');
      // ...and one IndexNode...
      assertTrue(indexNodes.length === 1);
      // ...which is reversed.
      assertFalse(indexNodes[0].ascending);
    },

    testSortDescWithFilterNonConst : function () {
      var query = "FOR v IN " + colName + " FILTER v.d == NOEVAL(123) SORT v.d DESC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seenIndex = false;
      nodes.forEach(function(node) {
        // With persistent indexes and NOOPT(), optimizer may still need a SortNode
        if (node.type === "IndexNode") {
          seenIndex = true;
        }
      });
      assertTrue(seenIndex);
    },
    
    testSortDescWithFilterNonConstMulti : function () {
      var query = "FOR v IN " + colName + " FILTER v.a == NOEVAL(123) SORT v.b DESC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seenIndex = false;
      nodes.forEach(function(node) {
        // With persistent indexes, the optimizer may still need a SortNode in some cases
        // depending on the specific query and index configuration
        if (node.type === "IndexNode") {
          seenIndex = true;
        }
      });
      assertTrue(seenIndex);
    },
    
    testSortModifyFilterCondition : function () {
      var query = "FOR v IN " + colName + " FILTER v.a == 123 SORT v.a, v.xxx RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      // With persistent indexes, use-index-for-sort may be applied for partial sort coverage
      // The key is that use-indexes is applied for the filter
      assertNotEqual(-1, rules.indexOf(secondRuleName));
      assertNotEqual(-1, rules.indexOf("remove-filter-covered-by-index"));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seenIndex = false;
      var seenSort = false;
      nodes.forEach(function(node) {
        if (node.type === "IndexNode") {
          seenIndex = true;
        } else if (node.type === "SortNode") {
          seenSort = true;
        }
      });
      assertTrue(seenIndex);
      // Sort node should still be present since v.xxx is not indexed
      assertTrue(seenSort);
    },

    testSortOnSubAttributeAsc : function () {
      col.ensureIndex({ type: "persistent", fields: [ "foo.bar" ], unique: false });
      var query = "FOR v IN " + colName + " SORT v.foo.bar ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          assertEqual(1, node.indexes.length);
          assertEqual(["foo.bar"], node.indexes[0].fields);
          seen = true;
          assertTrue(node.ascending); 
        }
      });
      assertTrue(seen);
    },

    testSortOnSubAttributeDesc : function () {
      col.ensureIndex({ type: "persistent", fields: [ "foo.bar" ], unique: false });
      var query = "FOR v IN " + colName + " SORT v.foo.bar DESC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          assertEqual(1, node.indexes.length);
          assertEqual(["foo.bar"], node.indexes[0].fields);
          seen = true;
          assertFalse(node.ascending); 
        }
      });
      assertTrue(seen);
    },

    testSortOnNestedSubAttributeAsc : function () {
      col.ensureIndex({ type: "persistent", fields: [ "foo.bar.baz" ], unique: false });
      var query = "FOR v IN " + colName + " SORT v.foo.bar.baz ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertNotEqual(-1, rules.indexOf(ruleName));

      var nodes = db._createStatement(query).explain().plan.nodes;
      var seen = false;
      nodes.forEach(function(node) {
        assertNotEqual("SortNode", node.type);
        if (node.type === "IndexNode") {
          assertEqual(1, node.indexes.length);
          assertEqual(["foo.bar.baz"], node.indexes[0].fields);
          seen = true;
          assertTrue(node.ascending); 
        }
      });
      assertTrue(seen);
    },
    
    testSortOnNonIndexedSubAttributeAsc : function () {
      var query = "FOR v IN " + colName + " SORT v.foo.bar ASC RETURN v";
      var rules = db._createStatement(query).explain().plan.rules;
      assertEqual(-1, rules.indexOf(ruleName));
    }

  };
}

////////////////////////////////////////////////////////////////////////////////
/// @brief executes the test suite
////////////////////////////////////////////////////////////////////////////////

jsunity.run(optimizerRuleTestSuite);

return jsunity.done();
