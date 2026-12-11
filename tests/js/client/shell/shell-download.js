/*jshint globalstrict:false, strict:false, sub: true */
/*global assertEqual, assertTrue, assertFalse */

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
var internal = require("internal");
var fs = require("fs");
const IM = global.instanceManager;

////////////////////////////////////////////////////////////////////////////////
/// @brief test attributes
////////////////////////////////////////////////////////////////////////////////

function DownloadSuite () {
  'use strict';
  var tempDir;
  var tempName;

  var buildUrlBroken = function (append) {
    return IM.url + "/_not-there" + append;
  };

  return {

////////////////////////////////////////////////////////////////////////////////
/// @brief set up
////////////////////////////////////////////////////////////////////////////////

    setUp : function () {
      // create a name for a temporary directory we will run all tests in
      // as we are creating a new name, this shouldn't collide with any existing
      // directories, and we can also remove our directory when the tests are
      // over
      tempDir = fs.join(fs.getTempFile('', false));

      try {
        // create this directory before any tests
        fs.makeDirectoryRecursive(tempDir);
        tempName = fs.join(tempDir, 'foo');
      }
      catch (err) {
      }
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief tear down
////////////////////////////////////////////////////////////////////////////////

    tearDown : function () {
      // some basic security checks as we don't want to unintentionally remove "." or "/"
      if (tempDir.length > 5) {
        // remove our temporary directory with all its subdirectories
        // we created it, so we don't care what's in it
        fs.removeDirectoryRecursive(tempDir);
      }
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test http GET error
////////////////////////////////////////////////////////////////////////////////

    testGetErrorNoReturn : function () {
      var response = internal.download(buildUrlBroken("?foo=1&bar=baz&code=404"),
                                       undefined, { timeout: 300 }, tempName );
      assertEqual(404, response.code);

      assertFalse(fs.exists(tempName));
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test http GET error
////////////////////////////////////////////////////////////////////////////////

    testGetErrorDirect : function () {
      var result, response = internal.download(buildUrlBroken("?foo=1&bar=baz&code=404"),
                                               undefined, { timeout: 300, returnBodyOnError: true });

      assertEqual(404, response.code);
     
      result = JSON.parse(response.body);
      assertTrue(result.error);
      assertEqual(404, result.code);
    },

////////////////////////////////////////////////////////////////////////////////
/// @brief test http GET error
////////////////////////////////////////////////////////////////////////////////

    testGetErrorSave : function () {
      var result, response = internal.download(buildUrlBroken("?foo=1&bar=baz&code=404"),
                                               undefined, { timeout: 300, returnBodyOnError: true },
                                               tempName);

      assertEqual(404, response.code);
      
      result = JSON.parse(fs.read(tempName));
      assertTrue(result.error);
      assertEqual(404, result.code);
    },
  };
}


////////////////////////////////////////////////////////////////////////////////
/// @brief executes the test suite
////////////////////////////////////////////////////////////////////////////////

jsunity.run(DownloadSuite);

return jsunity.done();

