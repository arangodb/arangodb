/*jshint globalstrict:false, strict:false */
/*global fail, assertEqual, assertTrue */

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
const internal = require("internal");
const errors = internal.errors;
const db = internal.db;
const isEnterprise = require("internal").isEnterprise();
const {
  launchPlainSnippetInBG,
  joinBGShells,
  cleanupBGShells
} = require('@arangodb/testutils/client-tools').run;
let IM = global.instanceManager;
// This timeout has already been incremented by a lot.
// If the tests still fail, consider it an issue with creating links.
const waitFor = IM.options.isInstrumented ? 120 * 10 : 120;

function ParallelIndexLinkCreateDropSuite() {
  'use strict';
  const cn = "UnitTestsCollectionIdx";
  const vn = "UnitTestsViewIdx";
  let clients = [];
  return {
    setUpAll : function () {
      clients = [];
      let c = IM.withPlanSync(() => {
        db._drop(cn);
        db._dropView(vn);
        db._createView(vn, "arangosearch", {});
        return db._create(cn);
      });

      // fill with some initial data
      let docs = [];
      for (let i = 0; i < 10 * 1000; ++i) {
        docs.push({ value1: i, value2: "test" + i });
        docs.push({ name_1: i.toString(), "value": [{ "nested_1": [{ "nested_2": "foo123"}]}]});
        if (docs.length === 5000) {
          c.insert(docs);
          docs = [];
        }
      }
    },

    tearDownAll : function () {
      db._drop(cn);
      db._dropView(vn);
    },
    
    testCreateDropInParallelViews: function () {
      const threads = 4;
      const iterations = 15;

      let c = require("internal").db._collection(cn);
      
      let viewMeta = {};
      let indexMeta = {};
      if (isEnterprise) {
        viewMeta = `{ links : { ${cn} : { includeAllFields: true, "value": { "nested": { "nested_1": {"nested": {"nested_2": {}}}}}} } }`;
        indexMeta = `{ type: 'inverted', name: 'inverted', fields: [
          {name: 'value1', analyzer: 'identity'},
          {name: 'value2', analyzer: 'identity'},
          {name: 'value3', analyzer: 'identity'},
          {"name": "value_nested", "nested": [{"name": "nested_1", "nested": [{"name": "nested_2"}]}]}
        ]}`;
      } else {
        viewMeta = `{ links : { ${cn} : { includeAllFields: true} } }`;
        indexMeta = `{ type: 'inverted', name: 'inverted', fields: [
          {name: 'value1', analyzer: 'identity'},
          {name: 'value2', analyzer: 'identity'},
          {name: 'value3', analyzer: 'identity'},
          {"name": "value_nested[*]"}
        ]}`;
      }

      for (let i = 0; i < threads; ++i) {
        let command = `
let db = require("internal").db;
let c = db._collection("${cn}");
`;

        if (i === 0) {
          command += `
let idx = db["${cn}"].ensureIndex({ type: "persistent", fields: ["value2"] });   
let ii = db["${cn}"].ensureIndex(${indexMeta}); 
db["${cn}"].dropIndex(idx); 
db["${cn}"].dropIndex(ii); 
`;
        } else {
          command += `
for (let iteration = 0; iteration < ${iterations}; ++iteration) {
  require("console").log("thread ${i}, iteration " + iteration);

  try {
    db._view("${vn}").properties(${viewMeta}, true);
    db._view("${vn}").properties({ links : { ${cn} : null }}, true);   
  } catch (err) {
    // concurrent modification of links can fail in the cluster
    console.warn("caught exception: " + String(err));
  }
  db._view("${vn}");
  c.indexes();
}
`;
        }

        command += `
c.insert({ _key: "done${i}", value: true });
`;
        clients.push(launchPlainSnippetInBG(
          command, 
          `testCreateDropInParallel${i}`));
      }

      // wait for the shells to complete
      joinBGShells(IM.options, clients, waitFor, cn);

      
      // check that all indexes except primary are gone
      assertEqual(1, c.indexes().length);

      let properties = db._view(vn).properties();
      assertEqual({}, properties.links);
    },
  };
}

jsunity.run(ParallelIndexLinkCreateDropSuite);

return jsunity.done();
