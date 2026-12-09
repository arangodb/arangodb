/* jshint globalstrict:false, strict:false, maxlen: 5000 */
/* global describe, before, after, it */
'use strict';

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

const expect = require('chai').expect;

const helper = require('@arangodb/aql-helper');
const isEqual = helper.isEqual;
const graphModule = require('@arangodb/general-graph');
const graphName = 'myUnittestGraph';
const db = require('internal').db;
const executeJson =  require("@arangodb/aql-helper").executeJson;


let graph;

const ruleName = 'optimize-traversals';
// various choices to control the optimizer:
const paramEnabled = { optimizer: { rules: [ '-all', '+' + ruleName ] } };
const paramDisabled = { optimizer: { rules: [ '+all', '-' + ruleName ] } };

const cleanup = () => {
  try {
    graphModule._drop(graphName, true);
  } catch (x) {
  }
};

const assertRuleIsUsed = (query) => {
  // assert the rule is not used when it's disabled
  const planDisabled = db._createStatement({query: query, bindVars:  { }, options:  paramDisabled}).explain();
  expect(planDisabled.plan.rules.indexOf(ruleName)).to.equal(-1, query);

  // assert the rule is used when it's enabled
  const planEnabled = db._createStatement({query: query, bindVars:  { }, options:  paramEnabled}).explain();
  expect(planEnabled.plan.rules.indexOf(ruleName)).to.not.equal(-1, query);
};

const assertResultsAreUnchanged = (query) => {
  // assert the rule is not used when it's disabled.
  const planDisabled = db._createStatement({query: query, bindVars:  { }, options:  paramDisabled}).explain();
  expect(planDisabled.plan.rules.indexOf(ruleName)).to.equal(-1, query);

  const resultDisabled = db._createStatement({query: query, bindVars:  { }, options:  paramDisabled}).execute().toArray();
  const resultEnabled = db._createStatement({query: query, bindVars:  { }, options:  paramEnabled}).execute().toArray();

  expect(isEqual(resultDisabled, resultEnabled)).to.equal(true, query);

  const opts = { allPlans: true, verbosePlans: true, optimizer: { rules: [ '-all', '+' + ruleName ] } };

  const plans = db._createStatement({query: query, bindVars:  {}, options:  opts}).explain().plans;
  plans.forEach(function (plan) {
    var jsonResult = executeJson(plan, { optimizer: { rules: [ '-all' ] }}).json;
    expect(jsonResult).to.deep.equal(resultDisabled, query);
  });
};

// //////////////////////////////////////////////////////////////////////////////
// / @brief test suite
// //////////////////////////////////////////////////////////////////////////////

describe('Rule optimize-traversals', () => {
  // / @brief set up
  before(() => {
    cleanup();
    graph = graphModule._create(graphName, [
      graphModule._relation('edges', 'circles', 'circles')]);

    // Add circle circles
    graph.circles.save({'_key': 'A', 'label': '1'});
    graph.circles.save({'_key': 'B', 'label': '2'});
    graph.circles.save({'_key': 'C', 'label': '3'});
    graph.circles.save({'_key': 'D', 'label': '4'});
    graph.circles.save({'_key': 'E', 'label': '5'});
    graph.circles.save({'_key': 'F', 'label': '6'});
    graph.circles.save({'_key': 'G', 'label': '7'});

    // Add relevant edges
    graph.edges.save('circles/A', 'circles/C', {theFalse: false, theTruth: true, 'label': 'foo'});
    graph.edges.save('circles/A', 'circles/B', {theFalse: false, theTruth: true, 'label': 'bar'});
    graph.edges.save('circles/B', 'circles/D', {theFalse: false, theTruth: true, 'label': 'blarg'});
    graph.edges.save('circles/B', 'circles/E', {theFalse: false, theTruth: true, 'label': 'blub'});
    graph.edges.save('circles/C', 'circles/F', {theFalse: false, theTruth: true, 'label': 'schubi'});
    graph.edges.save('circles/C', 'circles/G', {theFalse: false, theTruth: true, 'label': 'doo'});
  });

  // / @brief tear down
  after(cleanup);

  it('should not modify the result', () => {
    var queries = [
      `FOR v, e, p IN 1..5 OUTBOUND 'circles/A' GRAPH '${graphName}'
      FILTER p.edges[0].label == 'foo'
      RETURN {v,e,p}`,
      `FOR v, e, p IN 1..5 OUTBOUND 'circles/A' GRAPH '${graphName}'
      FILTER p.edges[1].label == 'foo'
      RETURN {v,e,p}`,
      `FOR v, e, p IN 1..5 OUTBOUND 'circles/A' GRAPH '${graphName}'
      FILTER p.edges[0].theTruth == true FILTER p.edges[0].label == 'foo'
      RETURN {v,e,p}`,
      `FOR v, e, p IN 1..5 OUTBOUND 'circles/A' GRAPH '${graphName}'
      FILTER p.edges[0].theTruth == true FILTER p.edges[1].label == 'foo'
      RETURN {v,e,p}`,
      `FOR v, e, p IN 1..5 OUTBOUND 'circles/A' GRAPH '${graphName}'
      FILTER p.edges[0].theTruth == true FILTER p.edges[0].label == 'foo'
      RETURN {v,e,p}`,
      `FOR v, e, p IN 1..5 OUTBOUND 'circles/A' GRAPH '${graphName}'
      FILTER p.edges[1].theTruth == true FILTER p.edges[1].label == 'foo'
      RETURN {v,e,p}`
    ];

    queries.forEach(query => assertRuleIsUsed(query));
    queries.forEach(query => assertResultsAreUnchanged(query));
  });

  describe('regression tests', () => {
    before(cleanup);
    after(cleanup);

    // https://github.com/arangodb/release-3.4/issues/91
    // Regression test: With 'optimize-traversals' enabled, the filter
    //   p.vertices[* FILTER CURRENT._id != 'V/1'].label ALL == true
    // was effectively changed to
    //   p.vertices[*].label ALL == true
    // . That is, inline expressions were ignored.
    it('inline expressions should not be changed', () => {
      // create data
      graph = graphModule._create(graphName, [
        graphModule._relation('E', 'V', 'V')]);

      graph.V.save({_key: '1', label: false});
      graph.V.save({_key: '2', label: true});
      graph.V.save({_key: '3', label: false});

      graph.E.save('V/1', 'V/2', {});
      graph.E.save('V/1', 'V/3', {});

      const query = `
        FOR v, e, p IN 1..10 OUTBOUND 'V/1' GRAPH '${graphName}'
        FILTER p.vertices[* FILTER CURRENT._id != 'V/1'].label ALL == true
        RETURN p.vertices
      `;

      assertResultsAreUnchanged(query);
    });
  });
});
