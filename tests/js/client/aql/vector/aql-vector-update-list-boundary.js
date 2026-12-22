/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global assertEqual */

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

const internal = require("internal");
const jsunity = require("jsunity");
const db = internal.db;
const {
    randomNumberGeneratorFloat,
} = require("@arangodb/testutils/seededRandom");
const {
    VectorIndexTrainingState,
    waitForVectorIndexState,
} = require("@arangodb/testutils/vector-index-common");

const collName = "UnitTestsVectorUpdateListBoundary";
const indexName = "vectorIndex";
const dimension = 128;
const numberOfDocs = 2000;
const halfWidth = 1e-3;

// All documents lie on the segment between two anchors, densely packed around
// their bisector, so with two lists many of them sit on the list boundary.
const anchors = () => {
    const gen = randomNumberGeneratorFloat(4711);
    const a = Array.from({length: dimension}, gen);
    const b = Array.from({length: dimension}, gen);
    return {a, b};
};

// purposfully create vectors on the boundary
const boundaryDocs = ({a, b}) => {
    return Array.from({length: numberOfDocs}, (_, i) => {
        const t = -halfWidth + 2 * halfWidth * i / (numberOfDocs - 1);
        return {
            _key: `doc${i}`,
            vector: a.map((x, j) => x + b[j] + t * (x - b[j])),
        };
    });
};

function VectorIndexUpdateListBoundarySuite() {
    let collection;
    let queryVector;

    return {
        setUpAll: function () {
            const ab = anchors();
            queryVector = ab.a.map((x, j) => x + ab.b[j]);
            collection = db._create(collName, {numberOfShards: 1});
            collection.insert(boundaryDocs(ab));
            collection.ensureIndex({
                name: indexName,
                type: "vector",
                fields: ["vector"],
                params: {metric: "cosine", dimension, nLists: 2},
            });
            waitForVectorIndexState(collection, indexName,
                                    [VectorIndexTrainingState.kReady]);
        },

        tearDownAll: function () {
            db._drop(collName);
        },

        testUpdatingNonVectorFieldLeavesNoStaleVectorEntries: function () {
            db._query(`FOR d IN @@c UPDATE d WITH {touched: true} IN @@c`,
                      {"@c": collName});

            const keys = db._query(`
                FOR d IN @@c
                  LET s = APPROX_NEAR_COSINE(d.vector, @q, {nProbe: 2})
                  SORT s DESC
                  LIMIT @limit
                  RETURN d._key`,
                {"@c": collName, q: queryVector, limit: 2 * numberOfDocs})
                .toArray();

            assertEqual(numberOfDocs, keys.length);
            assertEqual(numberOfDocs, new Set(keys).size);
        },
    };
}

jsunity.run(VectorIndexUpdateListBoundarySuite);

return jsunity.done();
