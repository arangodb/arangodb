/*jshint globalstrict:false, strict:false, maxlen: 500 */
/*global fail, assertEqual, assertTrue, assertFalse, assertNotEqual */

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
const jsunity = require("jsunity");
const errors = internal.errors;
const db = require("internal").db;
const {
    randomNumberGeneratorFloat,
    generateSeed,
} = require("@arangodb/testutils/seededRandom");
const {
    generateDocs,
    insertDocsAndAssertIndex,
    waitForVectorIndexState,
    VectorIndexTrainingState,
} = require("@arangodb/testutils/vector-index-common");
const isCluster = require("internal").isCluster();

const { versionHas } = require("@arangodb/test-helper");

const dbName = "vectorDB";
const collName = "coll";
const numberOfShards = 3;

////////////////////////////////////////////////////////////////////////////////
/// @brief test suite
////////////////////////////////////////////////////////////////////////////////

function VectorIndexCreateAndRemoveTestSuite() {
    let collection;
    const dimension = 500;
    const seed = generateSeed();
    let randomPoint;
    const insertedDocsCountFactor = isCluster ? numberOfShards : 1;
    const insertedDocsCount = 1500 * insertedDocsCountFactor;
    let insertedDocs = [];

    const assertUsesVectorIndex = (query, bindVars) => {
        const plan = db._createStatement({
            query,
            bindVars
        }).explain().plan;
        const indexNodes = plan.nodes.filter(
            n => n.type === "EnumerateNearVectorNode");
        assertEqual(1, indexNodes.length);
    };

    const assertSearchOnEmptyCollectionReturnsNothing = () => {
        const query = "FOR d IN " +
            collection.name() +
            " SORT APPROX_NEAR_L2(d.vector, @qp, {nProbe: 10}) " +
            "LIMIT 5 RETURN d._key";
        const bindVars = {
            qp: randomPoint
        };
        assertUsesVectorIndex(query, bindVars);

        assertEqual([], db._query(query, bindVars).toArray());

        const withFullCount = db._query(query, bindVars, {
            fullCount: true
        });
        assertEqual([], withFullCount.toArray());
        assertEqual(0, withFullCount.getExtra().stats.fullCount);
    };

    return {
        setUp: function() {
            db._useDatabase("_system");
            try {
                db._dropDatabase(dbName);
            } catch (e) {}
            db._createDatabase(dbName);
            db._useDatabase(dbName);

            collection = db._create(collName, {
                numberOfShards
            });

            let docs = [];
            let gen = randomNumberGeneratorFloat(seed);
            for (let i = 0; i < insertedDocsCount; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                if (i === 50) {
                    randomPoint = vector;
                }
                docs.push({
                    vector
                });
            }
            insertedDocs = [];
            insertDocsAndAssertIndex({
                collection, docs, seed,
                readyTimeoutSec: 120,
                indexName: "vector_l2",
                indexDef: {
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    params: {
                        metric: "l2",
                        dimension,
                        nLists: 10
                    },
                },
                onBatchInserted: (result) => insertedDocs.push(...result),
            });
        },

        tearDown: function() {
            db._useDatabase("_system");
            db._dropDatabase(dbName);
        },

        testInsertPoints: function() {
            let docs = [];
            let gen = randomNumberGeneratorFloat(seed);
            for (let i = 0; i < insertedDocsCount; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                docs.push({
                    vector
                });
            }
            collection.insert(docs);

            assertEqual(collection.count(), insertedDocsCount * 2);
        },

        testInsertVectorWithMixOfIntergerAndDoubleComponents: function() {
            let docs = [];
            let gen = randomNumberGeneratorFloat(seed);
            let vector = Array.from({
                length: dimension
            }, () => gen());
            vector[0] = 0;
            vector[1] = 1;
            vector[2] = 2;
            vector[3] = -1;

            docs.push({
                vector
            });
            collection.insert(docs);

            assertEqual(collection.count(), insertedDocsCount + 1);
        },

        testInsertPointsChangesSearchResults: function() {
            const query = "FOR d IN " +
                collection.name() +
                " SORT APPROX_NEAR_L2(d.vector, @qp, {nProbe: 10}) " +
                "LIMIT 5 RETURN d";

            const bindVars = {
                qp: randomPoint
            };
            const closesDocKeysPreInsert = db._query(query, bindVars).toArray().map(item => ({
                _key: item._key
            }));
            assertEqual(5, closesDocKeysPreInsert.length);

            let docs = [];
            for (let i = 0; i < 10; ++i) {
                docs.push({
                    vector: randomPoint
                });
            }
            collection.insert(docs);

            const closesDocKeysPostInsert = db._query(query, bindVars).toArray().map(item => ({
                _key: item._key
            }));
            assertEqual(5, closesDocKeysPostInsert.length);

            assertNotEqual(closesDocKeysPreInsert, closesDocKeysPostInsert);
        },

        testRemovePoints: function() {
            const docsToRemove = insertedDocs.slice(0, insertedDocs.length / 2).map(item => ({
                "_key": item._key
            }));

            collection.remove(docsToRemove);

            assertEqual(collection.count(), insertedDocsCount / 2);
        },

        testRemoveChangesSearchResults: function() {
            const query = "FOR d IN " +
                collection.name() +
                " SORT APPROX_NEAR_L2(d.vector, @qp) " +
                "LIMIT 5 RETURN d";

            const bindVars = {
                qp: randomPoint
            };
            const closesDocKeysPreRemove = db._query(query, bindVars).toArray().map(item => ({
                _key: item._key
            }));
            assertEqual(5, closesDocKeysPreRemove.length);

            collection.remove(closesDocKeysPreRemove);

            const closesDocKeysPostRemove = db._query(query, bindVars).toArray().map(item => ({
                _key: item._key
            }));
            assertEqual(5, closesDocKeysPostRemove.length);

            assertNotEqual(closesDocKeysPreRemove, closesDocKeysPostRemove);
        },

        testSearchOnTruncatedCollectionKeepsReadyIndexAndReturnsNothing: function() {
            collection.truncate();
            assertEqual(0, collection.count());
            assertTrue(waitForVectorIndexState(collection, "vector_l2",
                VectorIndexTrainingState.kReady, 1));

            assertSearchOnEmptyCollectionReturnsNothing();
        },

        testSearchAfterRemovingAllDocumentsReturnsNothing: function() {
            collection.remove(insertedDocs.map(item => ({
                "_key": item._key
            })));
            assertEqual(0, collection.count());
            assertTrue(waitForVectorIndexState(collection, "vector_l2",
                VectorIndexTrainingState.kReady, 1));

            assertSearchOnEmptyCollectionReturnsNothing();
        },
    };
}


function VectorIndexTestCreationWithVectors() {
    let collection;
    const dimension = 500;
    const seed = generateSeed();

    return {
        setUp: function() {
            db._useDatabase("_system");
            try {
                db._dropDatabase(dbName);
            } catch (e) {}
            db._createDatabase(dbName);
            db._useDatabase(dbName);

            collection = db._create(collName, {
                numberOfShards
            });
        },

        tearDown: function() {
            db._useDatabase("_system");
            db._dropDatabase(dbName);
        },

        testCreateVectorIndexWithZeroNLists: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 100; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                vector[0] = 0;
                docs.push({
                    vector
                });
            }
            collection.insert(docs);

            try {
                    collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 0,
                        trainingIterations: 10,
                    },
                });
              fail();
            } catch (e) {
                assertEqual(errors.ERROR_BAD_PARAMETER.code,
                    e.errorNum);
            }
        },

        testCreateVectorIndexNumberOfDocsPerCentroidDefaults: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 100; ++i) {
                const vector = Array.from({ length: dimension }, () => gen());
                docs.push({ vector });
            }
            collection.insert(docs);

            collection.ensureIndex({
                name: "vector_l2",
                type: "vector",
                fields: ["vector"],
                inBackground: false,
                params: {
                    metric: "l2",
                    dimension: dimension,
                    nLists: 1,
                    trainingIterations: 10,
                },
            });
            const idx = collection.getIndexes().find(i => i.name === "vector_l2");
            assertEqual(100, idx.params.numberOfDocsPerCentroid,
                "default numberOfDocsPerCentroid should be 100");
        },

        testCreateVectorIndexWithCustomNumberOfDocsPerCentroid: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 100; ++i) {
                const vector = Array.from({ length: dimension }, () => gen());
                docs.push({ vector });
            }
            collection.insert(docs);

            collection.ensureIndex({
                name: "vector_l2",
                type: "vector",
                fields: ["vector"],
                inBackground: false,
                params: {
                    metric: "l2",
                    dimension: dimension,
                    nLists: 1,
                    trainingIterations: 10,
                    numberOfDocsPerCentroid: 32,
                },
            });
            const idx = collection.getIndexes().find(i => i.name === "vector_l2");
            assertEqual(32, idx.params.numberOfDocsPerCentroid);
        },

        testCreateVectorIndexWithZeroNumberOfDocsPerCentroid: function() {
            try {
                collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                        numberOfDocsPerCentroid: 0,
                    },
                });
                fail();
            } catch (e) {
                assertEqual(errors.ERROR_BAD_PARAMETER.code, e.errorNum);
            }
        },

        testCreateVectorIndexWithVectorsContainingIntegersAndDoubles: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 100; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                vector[0] = 0;
                docs.push({
                    vector
                });
            }
            collection.insert(docs);

            try {
                collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });
            } catch (e) {
                assertEqual(undefined, e);
            }
        },

        testCreateVectorIndexWithDifferentDimensionVectors: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 100; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                docs.push({
                    vector
                });
            }
            collection.insert(docs);

            try {
                collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    params: {
                        metric: "l2",
                        dimension: dimension - 10,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });
              fail();
            } catch (e) {
                // This is for some reason handled differently...
                assertNotEqual(e, undefined);
            }
        },

        testCreatingVectorIndexWhenFieldNotPresent: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 20; ++i) {
                if (i > 10) {
                  const vector = Array.from({
                      length: dimension
                  }, () => gen());
                  docs.push({vector});
                } else {
                  docs.push({value: i});
                }
            }
            collection.insert(docs);

            try {
                collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    sparse: false,
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });
              fail();
            } catch (e) {
                assertEqual(errors.ERROR_BAD_PARAMETER.code, e.errorNum);
            }
        },

        testCreatingVectorIndexWhenFieldNotPresentAndSparse: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            // Insert enough documents with vectors to ensure each shard has at least one
            // With 3 shards, we need at least 3 documents with vectors, but use more for safety
            for (let i = 0; i < 30; ++i) {
                if (i > 10) {
                  const vector = Array.from({
                      length: dimension
                  }, () => gen());
                  docs.push({vector});
                } else {
                  docs.push({value: i});
                }
            }
            collection.insert(docs);

            try {
                collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    sparse: true,
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });
            } catch (e) {
                assertEqual(undefined, e);
            }
        },

        testUpdateAddsVectorFieldToDocumentWithoutItInSparseIndex: function() {
            let gen = randomNumberGeneratorFloat(seed);
            const newVector = () => Array.from({length: dimension}, () => gen());

            let docs = [];
            for (let i = 0; i < 30; ++i) {
                docs.push({_key: `vec_${i}`, vector: newVector()});
            }
            docs.push({_key: "noVector", value: 1});
            collection.insert(docs);

            collection.ensureIndex({
                name: "vector_l2",
                type: "vector",
                fields: ["vector"],
                inBackground: false,
                sparse: true,
                params: {
                    metric: "l2",
                    dimension: dimension,
                    nLists: 1,
                    trainingIterations: 10,
                },
            });
            assertTrue(waitForVectorIndexState(collection, "vector_l2",
                VectorIndexTrainingState.kReady));

            const vector = newVector();
            collection.update("noVector", {vector});

            const result = db._query(
                "FOR d IN " + collection.name() +
                " SORT APPROX_NEAR_L2(d.vector, @qp, {nProbe: 1}) " +
                "LIMIT 5 RETURN d._key", {qp: vector}).toArray();
            assertTrue(result.includes("noVector"), JSON.stringify(result));
        },

        testCreatingSameVectorIndexWithAndWithoutStoredValues: function() {
            try {
                collection.ensureIndex({
                    name: "vector_l2",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });

                collection.ensureIndex({
                    name: "vector_l2_stored",
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    storedValues: ["name", "value"],
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });
            } catch(e) {}

            const vectorIndexes = collection.getIndexes().filter(
                idx => idx.type === "vector"
            );
            assertEqual(1, vectorIndexes.length,
                "Should have only one vector index, not two");
        },

        testCreatingVectorIndexNoFields: function() {
            let gen = randomNumberGeneratorFloat(seed);

            let docs = [];
            for (let i = 0; i < 30; ++i) {
                if (i >= 20) {
                  // Documents with vector and all stored value fields
                  const vector = Array.from({
                      length: dimension
                  }, () => gen());
                  docs.push({vector, name: `doc_${i}`, category: `cat_${i % 3}`, value: i});
                } else if (i >= 10) {
                  // Documents with vector but missing some stored value fields
                  const vector = Array.from({
                      length: dimension
                  }, () => gen());
                  docs.push({vector, name: `doc_${i}`});
                } else {
                  // Documents without vector field
                  docs.push({name: `doc_${i}`, category: `cat_${i % 3}`, value: i});
                }
            }
            collection.insert(docs);

            try {
                collection.ensureIndex({
                    name: "vector_l2_stored",
                    type: "vector",
                    inBackground: false,
                    storedValues: ["name", "category", "value"],
                    params: {
                        metric: "l2",
                        dimension: dimension,
                        nLists: 1,
                        trainingIterations: 10,
                    },
                });
                fail();
            } catch (e) {
                assertEqual(errors.ERROR_BAD_PARAMETER.code, e.errorNum);
            }
        },
    };
}


function VectorIndexStoredValuesTestSuite() {
    let collection;
    const dimension = 128;
    const seed = generateSeed();
    let randomPoint;
    const insertedDocsCountFactor = isCluster ? numberOfShards : 1;
    const insertedDocsCount = 1500 * insertedDocsCountFactor;
    let insertedDocs = [];

    return {
        setUp: function() {
            db._useDatabase("_system");
            try {
                db._dropDatabase(dbName);
            } catch (e) {}
            db._createDatabase(dbName);
            db._useDatabase(dbName);

            collection = db._create(collName, {
                numberOfShards
            });

            // Insert test documents with various fields for storedValues testing
            let docs = [];
            let gen = randomNumberGeneratorFloat(seed);
            for (let i = 0; i < insertedDocsCount; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                if (i === 25) {
                    randomPoint = vector;
                }
                docs.push({
                    vector,
                    name: `doc_${i}`,
                    value: i * 10,
                    category: i % 3 === 0 ? "A" : i % 3 === 1 ? "B" : "C",
                    metadata: {
                        created: new Date().toISOString(),
                        tags: [`tag${i}`, `category${i % 3}`],
                        score: Math.random()
                    },
                    description: `This is document number ${i} with some description text`
                });
            }
            insertedDocs = [];
            insertDocsAndAssertIndex({
                collection, docs, seed,
                readyTimeoutSec: 120,
                indexName: "vector_l2_stored",
                indexDef: {
                    type: "vector",
                    fields: ["vector"],
                    inBackground: false,
                    storedValues: ["name", "value", "category", "metadata", "description"],
                    params: {
                        metric: "l2",
                        dimension,
                        nLists: 1
                    },
                },
                onBatchInserted: (result) => insertedDocs.push(...result),
            });
        },

        tearDown: function() {
            db._useDatabase("_system");
            db._dropDatabase(dbName);
        },

        testCreateVectorIndexWithStoredValues: function() {
            // Test creating a vector index with storedValues
            const indexInfo = collection.getIndexes().find(idx => idx.name === "vector_l2_stored");
            assertTrue(indexInfo !== undefined, "Vector index with storedValues should exist");
            assertEqual("vector", indexInfo.type);
            assertTrue(indexInfo.storedValues !== undefined, "storedValues should be defined");
            assertEqual(5, indexInfo.storedValues.length, "Should have 5 stored values");

            const expectedStoredValues = ["name", "value", "category", "metadata", "description"];
            for (let i = 0; i < expectedStoredValues.length; i++) {
                assertEqual(expectedStoredValues[i], indexInfo.storedValues[i],
                    `Stored value ${i} should match expected value`);
            }
        },

        testInsertDocumentsWithStoredValues: function() {
            // Test inserting documents when index has storedValues
            const initialCount = collection.count();

            let docs = [];
            let gen = randomNumberGeneratorFloat(seed);
            for (let i = 0; i < 10; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                docs.push({
                    vector,
                    name: `new_doc_${i}`,
                    value: (i + 100) * 5,
                    category: i % 2 === 0 ? "X" : "Y",
                    metadata: {
                        created: new Date().toISOString(),
                        tags: [`newtag${i}`],
                        score: Math.random()
                    },
                    description: `New document ${i}`
                });
            }

            const insertResult = collection.insert(docs);
            assertEqual(10, insertResult.length, "Should insert 10 documents");
            assertEqual(initialCount + 10, collection.count(), "Collection count should increase by 10");
        },

        testInsertDocumentsWithMissingStoredValues: function() {
            // Test inserting documents with missing storedValues fields
            const initialCount = collection.count();

            let docs = [];
            let gen = randomNumberGeneratorFloat(seed);
            for (let i = 0; i < 5; ++i) {
                const vector = Array.from({
                    length: dimension
                }, () => gen());
                // Missing storedValues fields
                docs.push({vector});
            }

            const insertResult = collection.insert(docs);
            assertEqual(5, insertResult.length, "Should insert 5 documents");
            assertEqual(initialCount + 5, collection.count(), "Collection count should increase by 5");
        },

        testRemoveDocumentsWithStoredValues: function() {
            // Test removing documents when index has storedValues
            const initialCount = collection.count();
            const docsToRemove = insertedDocs.slice(0, 10).map(item => ({
                "_key": item._key
            }));

            collection.remove(docsToRemove);
            assertEqual(initialCount - 10, collection.count(), "Collection count should decrease by 10");
        },

        testUpdateDocumentsWithStoredValues: function() {
            // Test updating documents when index has storedValues
            const docToUpdate = insertedDocs[0];
            const updateData = {
                name: "updated_name",
                value: 9999,
                category: "UPDATED",
                metadata: {
                    created: new Date().toISOString(),
                    tags: ["updated_tag"],
                    score: 0.999
                },
                description: "This document has been updated"
            };

            collection.update(docToUpdate._key, updateData);

            // Verify the update
            const updatedDoc = collection.document(docToUpdate._key);
            assertEqual("updated_name", updatedDoc.name);
            assertEqual(9999, updatedDoc.value);
            assertEqual("UPDATED", updatedDoc.category);
            assertEqual("This document has been updated", updatedDoc.description);
        },

        testReplaceDocumentsWithStoredValues: function() {
            // Test replacing documents when index has storedValues
            const docToReplace = insertedDocs[1];
            const replaceData = {
                vector: randomPoint, // Keep the same vector
                name: "replaced_name",
                value: 8888,
                category: "REPLACED",
                metadata: {
                    created: new Date().toISOString(),
                    tags: ["replaced_tag"],
                    score: 0.888
                },
                description: "This document has been completely replaced"
            };

            collection.replace(docToReplace._key, replaceData);

            // Verify the replacement
            const replacedDoc = collection.document(docToReplace._key);
            assertEqual("replaced_name", replacedDoc.name);
            assertEqual(8888, replacedDoc.value);
            assertEqual("REPLACED", replacedDoc.category);
            assertEqual("This document has been completely replaced", replacedDoc.description);
        },

        testStoredValuesWithDifferentDataTypes: function() {
            // Test storedValues with various data types
            let gen = randomNumberGeneratorFloat(seed);
            const vector = Array.from({
                length: dimension
            }, () => gen());

            const testDoc = {
                vector,
                name: "test_types", // string
                value: 42, // number
                category: "TEST", // string
                metadata: { // object
                    number: 123,
                    string: "test",
                    boolean: true,
                    array: [1, 2, 3],
                    nullValue: null
                },
                description: "Testing different data types" // string
            };

            const insertResult = collection.insert(testDoc);

            // Verify the document was inserted correctly*/
            const insertedDoc = collection.document(insertResult._key);
            assertEqual("test_types", insertedDoc.name);
            assertEqual(42, insertedDoc.value);
            assertEqual("TEST", insertedDoc.category);
            assertEqual("Testing different data types", insertedDoc.description);
            assertTrue(insertedDoc.metadata !== undefined);
            assertEqual(123, insertedDoc.metadata.number);
            assertEqual("test", insertedDoc.metadata.string);
            assertTrue(insertedDoc.metadata.boolean);
            assertEqual(3, insertedDoc.metadata.array.length);
        },

        testStoredValuesIndexSerialization: function() {
            // Test that storedValues are properly serialized in index definition
            const indexes = collection.getIndexes();
            const vectorIndex = indexes.find(idx => idx.name === "vector_l2_stored");

            assertTrue(vectorIndex !== undefined, "Vector index should exist");
            assertTrue(vectorIndex.storedValues !== undefined, "storedValues should be defined");
            assertEqual(5, vectorIndex.storedValues.length, "Should have 5 stored values");

            // Verify the storedValues array contains the expected fields
            const expectedFields = ["name", "value", "category", "metadata", "description"];
            for (const field of expectedFields) {
                assertTrue(vectorIndex.storedValues.includes(field),
                    `storedValues should include field: ${field}`);
            }
        },
    };
}


function VectorIndexInsertDuringTrainingSuite() {
    const IM = global.instanceManager;
    const dim = 500;
    const nLists = 10;
    const seed = generateSeed();
    let collection;

    return {
        setUp: function() {
            db._useDatabase("_system");
            try { db._dropDatabase(dbName); } catch (e) {}
            db._createDatabase(dbName);
            db._useDatabase(dbName);
            collection = db._create(collName, {numberOfShards: 1});

            const gen = randomNumberGeneratorFloat(seed);
            const numDocs = isCluster ? nLists * 3 + 500 : nLists + 500;
            const docs = generateDocs(gen, numDocs, dim);
            collection.insert(docs);
        },

        tearDown: function() {
            if (IM && IM.debugCanUseFailAt()) {
                IM.debugClearFailAt();
            }
            db._useDatabase("_system");
            try { db._dropDatabase(dbName); } catch (e) {}
        },

        testInsertWithoutVectorFieldFailsDuringTrainingDense: function() {
            if (!IM || !IM.debugCanUseFailAt()) {
                return;
            }

            IM.debugSetFailAt("RocksDBVectorIndex::pauseBeforeTraining");

            collection.ensureIndex({
                name: "vec_l2",
                type: "vector",
                fields: ["vector"],
                inBackground: true,
                sparse: false,
                params: {
                    metric: "l2",
                    dimension: dim,
                    nLists: nLists,
                    trainingIterations: 10,
                },
            });

            assertTrue(
                waitForVectorIndexState(
                    collection, "vec_l2",
                    VectorIndexTrainingState.kTraining, 30),
                "Index should reach training state"
            );

            // For a dense index the insert must be rejected even while
            // the index is still training — the vector field is mandatory.
            try {
                collection.insert({name: "no_vector_doc"});
                fail("Insert of document without vector field should fail " +
                     "for a dense index during training");
            } catch (e) {
                assertEqual(errors.ERROR_BAD_PARAMETER.code, e.errorNum);
            }
        },
    };
}

// Dropping a collection mid-build must not wedge the single build thread.
function VectorIndexDropDuringBuildSuite() {
    const IM = global.instanceManager;
    const dim = 100;
    const nLists = 10;
    const numDocs = nLists + 500;
    const indexName = "vec_l2";
    const ingestionPauseFP = "RocksDBVectorIndex::pauseBeforeIngestion";
    const docs = generateDocs(randomNumberGeneratorFloat(generateSeed()),
        numDocs, dim);

    function createIndexedCollection(name) {
        const collection = db._create(name, {numberOfShards: 1});
        collection.insert(docs);
        collection.ensureIndex({
            name: indexName,
            type: "vector",
            fields: ["vector"],
            inBackground: true,
            params: {metric: "l2", dimension: dim, nLists, trainingIterations: 10},
        });
        return collection;
    }

    function startPausedBuildAndDrop(name) {
        IM.debugSetFailAt(ingestionPauseFP);
        const collection = createIndexedCollection(name);
        assertTrue(
            waitForVectorIndexState(collection, indexName,
                VectorIndexTrainingState.kIngesting),
            "Index should reach ingesting state and pause at the FP");
        db._drop(name);
    }

    return {
        setUp: function() {
            db._useDatabase("_system");
            try { db._dropDatabase(dbName); } catch (e) {}
            db._createDatabase(dbName);
            db._useDatabase(dbName);
        },

        tearDown: function() {
            if (IM && IM.debugCanUseFailAt()) {
                IM.debugClearFailAt();
            }
            db._useDatabase("_system");
            try { db._dropDatabase(dbName); } catch (e) {}
        },

        testReleaseFpAfterDropAllowsNewBuildToComplete: function() {
            if (!IM || !IM.debugCanUseFailAt() || isCluster) {
                return;
            }
            startPausedBuildAndDrop("pausedColl");
            IM.debugClearFailAt();

            const fresh = createIndexedCollection("freshColl");
            assertTrue(
                waitForVectorIndexState(fresh, indexName,
                    VectorIndexTrainingState.kReady),
                "New vector index must reach ready, proving the build thread " +
                "was not wedged by the drop");
        },

        testKeepFpAfterDropStillPicksUpNewBuild: function() {
            if (!IM || !IM.debugCanUseFailAt() || isCluster) {
                return;
            }
            startPausedBuildAndDrop("pausedColl");

            const fresh = createIndexedCollection("freshColl");
            assertTrue(
                waitForVectorIndexState(fresh, indexName,
                    VectorIndexTrainingState.kIngesting),
                "New vector index must reach ingesting, proving the build " +
                "thread was not wedged by the drop");
            assertFalse(
                waitForVectorIndexState(fresh, indexName,
                    VectorIndexTrainingState.kReady),
                "New vector index must not reach ready while the FP is set");
        },
    };
}

function VectorIndexFactoryStringTestSuite() {
    let collection;
    const dimension = 128;
    const indexName = "vector_factory";
    const seed = generateSeed();
    const docsPerShard = 100;

    const ensureIndexWithParams = (params) => collection.ensureIndex({
        name: indexName,
        type: "vector",
        fields: ["vector"],
        inBackground: false,
        params: { metric: "l2", dimension, ...params },
    });

    const assertEnsureIndexRejected = (params) => {
        try {
            ensureIndexWithParams(params);
            fail();
        } catch (e) {
            assertEqual(errors.ERROR_BAD_PARAMETER.code, e.errorNum);
        }
        assertEqual(undefined,
            collection.getIndexes().find(i => i.name === indexName));
    };

    const assertIndexReady = (expectedNLists) => {
        assertTrue(waitForVectorIndexState(collection, indexName,
            VectorIndexTrainingState.kReady));
        const idx = collection.getIndexes().find(i => i.name === indexName);
        assertEqual(expectedNLists, idx.params.nLists);
    };

    return {
        setUp: function() {
            db._useDatabase("_system");
            db._createDatabase(dbName);
            db._useDatabase(dbName);

            collection = db._create(collName, { numberOfShards });
            const shards = isCluster ? numberOfShards : 1;
            collection.insert(generateDocs(randomNumberGeneratorFloat(seed),
                docsPerShard * shards, dimension));
        },

        tearDown: function() {
            db._useDatabase("_system");
            db._dropDatabase(dbName);
        },

        testFixedFactoryWithMatchingNLists: function() {
            ensureIndexWithParams({ factory: "IVF15,Flat", nLists: 15 });
            assertIndexReady(15);
        },

        testFactoryTemplateWithFixedNLists: function() {
            ensureIndexWithParams({ factory: "IVF{},Flat", nLists: 15 });
            assertIndexReady(15);
        },

        testFixedFactoryWithMismatchedNListsFails: function() {
            assertEnsureIndexRejected({ factory: "IVF15,Flat", nLists: 20 });
        },

        testFixedFactoryWithoutNListsFails: function() {
            // nLists defaults to a scaling spec, which a fixed IVF count
            // contradicts.
            assertEnsureIndexRejected({ factory: "IVF15,Flat" });
        },

        testNonIvfFactoryFails: function() {
            assertEnsureIndexRejected({ factory: "Flat", nLists: 15 });
        },

        testUnparseableFactoryFails: function() {
            assertEnsureIndexRejected({ factory: "IVF15,Random", nLists: 15 });
        },

        testFactoryIncompatibleWithDimensionFails: function() {
            // PQ requires the dimension to be divisible by the number of
            // sub-quantizers.
            assertEnsureIndexRejected({ factory: "IVF15,PQ7", nLists: 15 });
        },
    };
}

jsunity.run(VectorIndexCreateAndRemoveTestSuite);
jsunity.run(VectorIndexStoredValuesTestSuite);

jsunity.run(VectorIndexTestCreationWithVectors);
jsunity.run(VectorIndexInsertDuringTrainingSuite);
jsunity.run(VectorIndexDropDuringBuildSuite);
jsunity.run(VectorIndexFactoryStringTestSuite);

return jsunity.done();
