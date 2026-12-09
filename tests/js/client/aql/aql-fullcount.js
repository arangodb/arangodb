/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertUndefined, assertEqual, assertFalse */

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

const jsunity = require("jsunity");
const db = require("@arangodb").db;

function executeQuery(query, bindVars = null, options = {}) {
  let stmt = db._createStatement({query, bindVars: bindVars, options: options});
  return stmt.execute();
};

function optimizerFullcountTestSuite () {
  let c;

  return {
    setUpAll : function () {
      db._drop("UnitTestsCollection");
      c = db._create("UnitTestsCollection");

      c.save({ values: [ "foo", "bar" ]});
      c.save({ values: [ "bar" ]});
      c.save({ values: [ "baz" ]});
    },

    tearDownAll : function () {
      db._drop("UnitTestsCollection");
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test no fullcount
////////////////////////////////////////////////////////////////////////////////

    testNoFullcount : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 LIMIT 10 RETURN doc", null, { }); 

      assertFalse(result.getExtra().stats.hasOwnProperty('fullCount'));
      assertEqual(2, result.toArray().length);
    },
    
    testFullcount : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 LIMIT 10 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(2, result.toArray().length);
    },

    testNoFullcountUsingLimitOnlyInSubquery : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 RETURN doc", null, { }); 

      assertFalse(result.getExtra().stats.hasOwnProperty('fullCount'));
      assertEqual(2, result.toArray().length);
    },
    
    testFullcountUsingLimitOnlyInSubquery : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(2, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testWithFullcount : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 LIMIT 10 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(2, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testWithFullcountUsingLimit : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' RETURN true) FILTER LENGTH(found) > 0 LIMIT 1 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },
    
    testWithFullcountUsingLimitInSubquery : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(2, result.toArray().length);
    },
    
    testWithFullcountUsingLimitInSubqueryAndMain : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 1 RETURN true) FILTER LENGTH(found) > 0 LIMIT 1 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },
    
    testWithFullcountUsingLimitInLaterSubquery : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LIMIT 1 LET values = doc.values LET found = (FOR value IN values FILTER value == 'bar' || value == 'foo' LIMIT 0 RETURN true) FILTER LENGTH(found) >= 0 RETURN doc", null, { fullCount: true }); 

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testWithFullCountSingleLevel : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection FILTER 'bar' IN doc.values LIMIT 10 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(2, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testWithFullCountSingleLevelUsingLimit : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection FILTER 'bar' IN doc.values LIMIT 1 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LIMIT 100 RETURN doc", null, { fullCount: true }); 

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(3, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit2 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LIMIT 1, 100 RETURN doc", null, { fullCount: true }); 

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(2, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit3 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LIMIT 2, 100 RETURN doc", null, { fullCount: true }); 

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit4 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LIMIT 3, 100 RETURN doc", null, { fullCount: true }); 

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(0, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit5 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection LIMIT 10000, 100 RETURN doc", null, { fullCount: true }); 

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(0, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit6 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection FILTER 'bar' IN doc.values LIMIT 1, 10 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit7 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection FILTER 'bar' IN doc.values LIMIT 10, 10 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(0, result.toArray().length);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test with fullcount
////////////////////////////////////////////////////////////////////////////////

    testHigherLimit8 : function () {
      var result = executeQuery("FOR doc IN UnitTestsCollection FILTER 'bar' IN doc.values LIMIT 1000, 1 RETURN doc", null, { fullCount: true }); 

      assertEqual(2, result.getExtra().stats.fullCount);
      assertEqual(0, result.toArray().length);
    },

    testJoin1 : function () {
      let result = executeQuery("FOR doc1 IN UnitTestsCollection LIMIT 1 FOR doc2 IN UnitTestsCollection RETURN 1", null, { fullCount: true });

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(3, result.toArray().length);
    },

    testJoin2 : function () {
      let result = executeQuery("FOR doc1 IN UnitTestsCollection LIMIT 1 FOR doc2 IN UnitTestsCollection FILTER doc1._id == doc2._id RETURN 1", null, { fullCount: true });

      assertEqual(3, result.getExtra().stats.fullCount);
      assertEqual(1, result.toArray().length);
    },

    // COLLECT WITH COUNT always yields one row, fullCount must not count that
    // row twice when LIMIT consumes it and then fast-forwards for fullCount.
    testCollectWithCountLimitFullCount : function () {
      let result = executeQuery(
        "FOR doc IN UnitTestsCollection COLLECT WITH COUNT INTO n LIMIT 0, 1 RETURN n",
        null, { fullCount: true });

      assertEqual([3], result.toArray());
      assertEqual(1, result.getExtra().stats.fullCount);
    },

    // COLLECT AGGREGATE without group keys returns one row even for empty input.
    // Ensure fullCount does not count this row twice.
    testCollectAggregateEmptyInputLimitFullCount : function () {
      let result = executeQuery(
        "FOR doc IN UnitTestsCollection FILTER false COLLECT AGGREGATE m = MAX(doc.values) LIMIT 0, 1 RETURN m",
        null, { fullCount: true });

      assertEqual([null], result.toArray());
      assertEqual(1, result.getExtra().stats.fullCount);
    },

    // If the empty row is skipped first, fullCount must still count it only once.
    testCollectAggregateEmptyInputOffsetFullCount : function () {
      let result = executeQuery(
        "FOR doc IN UnitTestsCollection FILTER false COLLECT AGGREGATE m = MAX(doc.values) LIMIT 1, 1 RETURN m",
        null, { fullCount: true });

      assertEqual([], result.toArray());
      assertEqual(1, result.getExtra().stats.fullCount);
    },

    // COR-1112: COLLECT AGGREGATE without group keys is one row. Returning it
    // must not make fullCount count that row again.
    testCollectAggregateNoGroupKeysLimitFullCount : function () {
      let result = executeQuery(
        "FOR doc IN UnitTestsCollection COLLECT AGGREGATE m = MAX(LENGTH(doc.values)) LIMIT 0, 1 RETURN m",
        null, { fullCount: true });

      assertEqual([2], result.toArray());
      assertEqual(1, result.getExtra().stats.fullCount);
    },

    // Skipping that row, or asking for no rows, must still report fullCount 1.
    testCollectAggregateNoGroupKeysOffsetFullCount : function () {
      let skipped = executeQuery(
        "FOR doc IN UnitTestsCollection COLLECT AGGREGATE m = MAX(LENGTH(doc.values)) LIMIT 1, 1 RETURN m",
        null, { fullCount: true });
      assertEqual([], skipped.toArray());
      assertEqual(1, skipped.getExtra().stats.fullCount);

      let none = executeQuery(
        "FOR doc IN UnitTestsCollection COLLECT AGGREGATE m = MAX(LENGTH(doc.values)) LIMIT 0, 0 RETURN m",
        null, { fullCount: true });
      assertEqual([], none.toArray());
      assertEqual(1, none.getExtra().stats.fullCount);
    }

  };
}

function optimizerFullcountQueryTestSuite () {
  let c;

  return {
    setUp : function () {
      db._drop("UnitTestsCollection");
      c = db._create("UnitTestsCollection");
      c.ensureIndex({ type: "geo", fields: ["location"] }); 
      c.insert([
        { location: [2, 0] },
        { location: [3, 0] },
        { location: [4, 0] },
        { location: [6, 0] }
      ]); 
    },

    tearDown : function () {
      db._drop("UnitTestsCollection");
    },

    testQueryRegression : function () {
      let result = executeQuery("FOR e IN " + c.name() + " SORT DISTANCE(e.location[0], e.location[1], 0, 0) LIMIT 2, 2 RETURN e", null, { fullCount: true }).toArray();
      assertEqual(2, result.length);
      assertEqual([4, 0], result[0].location);
      assertEqual([6, 0], result[1].location);
    },
    
  };
}

jsunity.run(optimizerFullcountTestSuite);
jsunity.run(optimizerFullcountQueryTestSuite);

return jsunity.done();

