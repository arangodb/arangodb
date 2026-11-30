////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
///
/// Licensed under the Business Source License 1.1 (the "License");
/// you may not use this file except in compliance with the License.
/// You may obtain a copy of the License at
///
///     https://github.com/arangodb/arangodb/blob/devel/LICENSE
///
/// Unless required by applicable law or agreed to in writing, software
/// distributed under the License is distributed on an "AS IS" BASIS,
/// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
/// See the License for the specific language governing permissions and
/// limitations under the License.
///
/// Copyright holder is ArangoDB GmbH, Cologne, Germany
////////////////////////////////////////////////////////////////////////////////

#include <gtest/gtest.h>

#include "Indexes/VectorIndexTestDefinitions.h"
#include "RocksDBEngine/StorageEngineIndexTest.h"

#include "Basics/AttributeNameParser.h"
#include "Basics/ResultAssertions.h"
#include "Basics/StaticStrings.h"
#include "Basics/VelocyPackAssertions.h"
#include "RocksDBEngine/RocksDBIndex.h"
#include "RocksDBEngine/RocksDBIndexFactory.h"
#include "RocksDBEngine/RocksDBVectorIndex.h"
#include "VectorIndex/Definition.h"

#include <faiss/IndexFlat.h>
#include <faiss/IndexIVFFlat.h>
#include <faiss/impl/io.h>
#include <faiss/index_io.h>
#include <velocypack/Builder.h>
#include <velocypack/Collection.h>
#include <velocypack/Iterator.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace arangodb;
using namespace arangodb::tests;
using namespace arangodb::velocypack;

namespace {

VPackBuilder toVPack(Index const& index, Index::Serialize flag) {
  VPackBuilder builder;
  index.toVelocyPack(builder, Index::makeFlags(flag));
  return builder;
}

std::optional<std::string_view> stringAt(VPackSlice object,
                                         std::string_view key) {
  if (auto const value = object.get(key); value.isString()) {
    return value.stringView();
  }
  return std::nullopt;
}

std::vector<std::string> storedValuePaths(Index const& index) {
  std::vector<std::string> paths;
  for (auto const& field : index.storedValues()) {
    std::string path;
    basics::TRI_AttributeNamesToString(field, path);
    paths.push_back(std::move(path));
  }
  return paths;
}

vector::FormatVersion formatVersionOf(Index const& index) {
  return static_cast<RocksDBVectorIndex const&>(index).formatVersion();
}

VPackBuilder withId(VPackSlice definition, VPackValue id) {
  VPackBuilder idObject;
  idObject.openObject();
  idObject.add(StaticStrings::IndexId, id);
  idObject.close();
  return VPackCollection::merge(definition, idObject.slice(),
                                /*mergeValues*/ false);
}

VPackBuilder preMigrationMarker() {
  faiss::IndexFlatL2 quantizer(2);
  faiss::IndexIVFFlat ivf(&quantizer, 2, 1);
  std::vector<float> const points{0, 0, 1, 1, 2, 2, 3, 3};
  ivf.train(4, points.data());
  faiss::VectorIOWriter faissBytes;
  faiss::write_index(&ivf, &faissBytes);

  // fresh objectId, so there's no metadata slot and the definition is used
  VPackBuilder marker;
  {
    VPackObjectBuilder guard(&marker);
    marker.add(VPackObjectIterator(
        R"({"id":"4712","type":"vector","name":"vec",)"
        R"("fields":["embedding"],"objectId":"98766",)"
        R"("unique":false,"sparse":false,)"
        R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack));
    // by hand so the shape can't follow a reader change
    VPackObjectBuilder trainedData(&marker, "trainedData");
    VPackArrayBuilder codeData(&marker, "codeData");
    for (auto const byte : faissBytes.data) {
      marker.add(VPackValue(uint32_t{byte}));
    }
  }
  return marker;
}

}  // namespace

class StorageEngineVectorIndexTest : public StorageEngineIndexTest {
 protected:
  Result normalize(VPackSlice definition, VPackBuilder& normalized) {
    return engine().indexFactory().enhanceIndexDefinition(
        definition, normalized, /*isCreation*/ true, *_database);
  }

  // makeIndex alone skips the vector checks
  std::shared_ptr<Index> createNormalized(VPackSlice definition) {
    VPackBuilder normalized;
    auto const res = normalize(definition, normalized);
    EXPECT_TRUE(IsOk(res));
    return res.ok() ? makeIndex(normalized.slice()) : nullptr;
  }

  std::shared_ptr<Index> loadIndex(VPackSlice marker) {
    return engine().indexFactory().prepareIndexFromSlice(
        marker, /*generateKey*/ false, *_collection,
        /*isClusterConstructor*/ true);
  }

  // same call as a single server restore
  std::shared_ptr<Index> restore(VPackSlice dump) {
    _restored = makeCollection(*_database, "restored");
    bool created = false;
    auto index = _restored->getPhysical()
                     ->createIndex(dump, /*restore*/ true, created)
                     .waitAndGet();
    EXPECT_TRUE(created);
    return index;
  }

  void TearDown() override {
    _restored.reset();
    StorageEngineIndexTest::TearDown();
  }

  std::shared_ptr<LogicalCollection> _restored;
};

TEST_F(StorageEngineVectorIndexTest, MinimalDefinitionSerializesWithDefaults) {
  auto index = createNormalized(minimalVectorDefinition());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->type(), IndexType::Vector);

  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_EQ(stringAt(out.slice(), StaticStrings::IndexId),
            std::to_string(index->id().id()));
  EXPECT_TRUE(stringAt(out.slice(), StaticStrings::IndexName)
                  .value_or("")
                  .starts_with("idx_"));
  EXPECT_TRUE(EqualsVPack(
      R"({"type":"vector","fields":["embedding"],"unique":false,)"
      R"("sparse":false,"params":{"dimension":2,"metric":"l2",)"
      R"("nLists":{"strategy":"autoSqrt","multiplier":4,"minNLists":2,)"
      R"("tiers":[{"threshold":1000000,"fixedValue":16384},)"
      R"({"threshold":10000000,"fixedValue":65536},)"
      R"({"threshold":300000000,"fixedValue":131072}]},)"
      R"("trainingIterations":25,"defaultNProbe":1,)"
      R"("numberOfDocsPerCentroid":100},)"
      R"("trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack,
      withoutKeys(out.slice(),
                  {StaticStrings::IndexId, StaticStrings::IndexName})
          .slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       DefinitionWithEveryOptionSerializesAllOfThem) {
  auto index = createNormalized(fullVectorDefinition());
  ASSERT_NE(index, nullptr);

  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_TRUE(EqualsVPack(
      R"({"type":"vector","name":"vec","fields":["embedding"],)"
      R"("unique":false,"sparse":true,)"
      R"("params":{"dimension":4,"metric":"cosine","nLists":3,)"
      R"("factory":"IVF3,Flat","trainingIterations":10,)"
      R"("defaultNProbe":2,"numberOfDocsPerCentroid":50},)"
      R"("storedValues":["a","b.c"],"trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack,
      withoutKeys(out.slice(), {StaticStrings::IndexId}).slice()));
}

TEST_F(StorageEngineVectorIndexTest, ScalingNListsSerializesWithDefaultTiers) {
  auto index = createNormalized(
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"innerProduct",)"
      R"("nLists":{"strategy":"autoSqrt","multiplier":2,"minNLists":5},)"
      R"("factory":"IVF{},Flat"}})"_vpack);
  ASSERT_NE(index, nullptr);

  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_TRUE(EqualsVPack(
      R"({"dimension":2,"metric":"innerProduct",)"
      R"("nLists":{"strategy":"autoSqrt","multiplier":2,"minNLists":5,)"
      R"("tiers":[{"threshold":1000000,"fixedValue":16384},)"
      R"({"threshold":10000000,"fixedValue":65536},)"
      R"({"threshold":300000000,"fixedValue":131072}]},)"
      R"("factory":"IVF{},Flat","trainingIterations":25,)"
      R"("defaultNProbe":1,"numberOfDocsPerCentroid":100})"_vpack,
      out.slice().get("params")));
}

TEST_F(StorageEngineVectorIndexTest, InternalsMarkerRoundTripsThroughReload) {
  for (auto const& definition :
       {minimalVectorDefinition(), fullVectorDefinition()}) {
    SCOPED_TRACE(definition.slice().toJson());
    auto index = createNormalized(definition);
    ASSERT_NE(index, nullptr);

    auto marker = toVPack(*index, Index::Serialize::Internals);
    EXPECT_EQ(stringAt(marker.slice(), StaticStrings::ObjectId),
              std::to_string(
                  std::static_pointer_cast<RocksDBIndex>(index)->objectId()));
    EXPECT_TRUE(EqualsVPack(
        toVPack(*index, Index::Serialize::Basics).slice(),
        withoutKeys(marker.slice(), {StaticStrings::ObjectId}).slice()));

    auto reloaded = loadIndex(marker.slice());
    ASSERT_NE(reloaded, nullptr);
    EXPECT_EQ(reloaded->type(), IndexType::Vector);
    EXPECT_TRUE(
        EqualsVPack(marker.slice(),
                    toVPack(*reloaded, Index::Serialize::Internals).slice()));
  }
}

TEST_F(StorageEngineVectorIndexTest, OldMarkerReloadsWithTodaysDefaults) {
  // frozen on-disk format, fix the reader rather than this literal
  auto index =
      loadIndex(R"({"id":"4711","type":"vector","fields":["embedding"],)"
                R"("objectId":"98765",)"
                R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack);
  ASSERT_NE(index, nullptr);

  EXPECT_TRUE(EqualsVPack(
      R"({"id":"4711","type":"vector","name":"idx_4711",)"
      R"("fields":["embedding"],"objectId":"98765",)"
      R"("unique":false,"sparse":false,)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
      R"("trainingIterations":25,"defaultNProbe":1,)"
      R"("numberOfDocsPerCentroid":100},)"
      R"("trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack,
      toVPack(*index, Index::Serialize::Internals).slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       PreMigrationMarkerLoadsTrainedDataFromDefinition) {
  auto index = loadIndex(preMigrationMarker().slice());
  ASSERT_NE(index, nullptr);
  auto out = toVPack(*index, Index::Serialize::Internals);
  EXPECT_EQ(stringAt(out.slice(), StaticStrings::IndexTrainingState),
            StaticStrings::IndexTrainingStateReady);
  EXPECT_TRUE(EqualsVPack(R"(1)"_vpack,
                          out.slice().get(StaticStrings::IndexResolvedNLists)));

  // trainedData is never written back, so its own marker reloads untrained
  EXPECT_TRUE(out.slice().get("trainedData").isNone());
  auto reloaded = loadIndex(out.slice());
  ASSERT_NE(reloaded, nullptr);
  EXPECT_EQ(stringAt(toVPack(*reloaded, Index::Serialize::Basics).slice(),
                     StaticStrings::IndexTrainingState),
            StaticStrings::IndexTrainingStateUnusable);
}

TEST_F(StorageEngineVectorIndexTest, FormatVersionIsV1OnlyForPreMigration) {
  // not in toVelocyPack, but entries are decoded by it
  auto fresh = createNormalized(minimalVectorDefinition());
  ASSERT_NE(fresh, nullptr);
  EXPECT_EQ(formatVersionOf(*fresh), vector::kCurrentVectorIndexFormatVersion);

  auto preMigration = loadIndex(preMigrationMarker().slice());
  ASSERT_NE(preMigration, nullptr);
  EXPECT_EQ(formatVersionOf(*preMigration), vector::FormatVersion::kV1);
}

TEST_F(StorageEngineVectorIndexTest, StoredValuesKeepTheirOrderThroughReload) {
  // entries keep the values by position, a reorder would misread them
  auto const expected = R"(["b.c","a"])"_vpack;
  std::vector<std::string> const expectedPaths{"b.c", "a"};
  auto index = createNormalized(
      R"({"type":"vector","fields":["embedding"],"storedValues":["b.c","a"],)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack);
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(storedValuePaths(*index), expectedPaths);

  auto marker = toVPack(*index, Index::Serialize::Internals);
  EXPECT_TRUE(EqualsVPack(
      expected, marker.slice().get(StaticStrings::IndexStoredValues)));

  auto reloaded = loadIndex(marker.slice());
  ASSERT_NE(reloaded, nullptr);
  // insert writes from this list
  EXPECT_EQ(storedValuePaths(*reloaded), expectedPaths);
  EXPECT_TRUE(
      EqualsVPack(expected, toVPack(*reloaded, Index::Serialize::Internals)
                                .slice()
                                .get(StaticStrings::IndexStoredValues)));
}

TEST_F(StorageEngineVectorIndexTest, ErrorMessageOnlyWhileUnusable) {
  auto untrained = createNormalized(minimalVectorDefinition());
  ASSERT_NE(untrained, nullptr);
  EXPECT_TRUE(toVPack(*untrained, Index::Serialize::Basics)
                  .slice()
                  .hasKey(StaticStrings::ErrorMessage));

  auto trained = loadIndex(preMigrationMarker().slice());
  ASSERT_NE(trained, nullptr);
  auto out = toVPack(*trained, Index::Serialize::Basics);
  EXPECT_EQ(stringAt(out.slice(), StaticStrings::IndexTrainingState),
            StaticStrings::IndexTrainingStateReady);
  EXPECT_FALSE(out.slice().hasKey(StaticStrings::ErrorMessage));
}

TEST_F(StorageEngineVectorIndexTest,
       MatchesDefinitionComparesFieldsFlagsAndParams) {
  auto index = createNormalized(
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack);
  ASSERT_NE(index, nullptr);

  struct Case {
    VPackString definition;
    bool matches;
  };
  std::vector<Case> const cases{
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
       true},
      // params are compared after parsing, so explicit defaults match
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
       R"("trainingIterations":25,"defaultNProbe":1,)"
       R"("numberOfDocsPerCentroid":100}})"_vpack,
       true},
      {R"({"type":"vector","fields":["embedding"],"name":"other",)"
       R"("sparse":false,"unique":false,)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
       true},
      {R"({"type":"vector","fields":["embedding"],"storedValues":["x"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
       true},
      {R"({"type":"vector","fields":["other"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],"sparse":true,)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],"unique":true,)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":3,"metric":"l2","nLists":1}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"cosine","nLists":1}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":2}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
       R"("trainingIterations":10}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
       R"("defaultNProbe":2}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
       R"("numberOfDocsPerCentroid":50}})"_vpack,
       false},
      {R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
       R"("factory":"IVF1,Flat"}})"_vpack,
       false},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    EXPECT_EQ(index->matchesDefinition(c.definition), c.matches);
  }
}

TEST_F(StorageEngineVectorIndexTest,
       MatchesDefinitionShortCircuitsOnIdButStillComparesParams) {
  auto const definition =
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack;
  auto index = createNormalized(definition);
  ASSERT_NE(index, nullptr);
  auto const id = std::to_string(index->id().id());
  auto const otherId = std::to_string(index->id().id() + 1);

  EXPECT_TRUE(index->matchesDefinition(
      withId(R"({"type":"vector","fields":["other"],"sparse":true,)"
             R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
             VPackValue(id))
          .slice()));
  EXPECT_FALSE(index->matchesDefinition(
      withId(R"({"type":"vector","fields":["embedding"],)"
             R"("params":{"dimension":3,"metric":"l2","nLists":1}})"_vpack,
             VPackValue(id))
          .slice()));
  EXPECT_FALSE(index->matchesDefinition(
      withId(definition, VPackValue(otherId)).slice()));
  // a numeric id never matches
  EXPECT_FALSE(index->matchesDefinition(
      withId(definition, VPackValue(index->id().id())).slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       EnsuringMatchingDefinitionReturnsExistingIndex) {
  auto index = createNormalized(
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack);
  ASSERT_NE(index, nullptr);

  VPackBuilder normalized;
  ASSERT_TRUE(IsOk(
      normalize(R"({"type":"vector","name":"other","fields":["embedding"],)"
                R"("storedValues":["x"],)"
                R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
                normalized)));
  bool created = true;
  auto existing =
      _collection->createIndex(normalized.slice(), created).waitAndGet();

  EXPECT_FALSE(created);
  ASSERT_NE(existing, nullptr);
  EXPECT_EQ(existing->id(), index->id());
}

TEST_F(StorageEngineVectorIndexTest, DumpRestoresToTheSameDefinition) {
  auto index = createNormalized(fullVectorDefinition());
  ASSERT_NE(index, nullptr);
  auto dump = toVPack(*index, Index::Serialize::Inventory);

  auto restored = restore(dump.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      dump.slice(), toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest, FrozenDumpRestores) {
  // frozen dump format, fix the reader rather than this literal
  auto const dump =
      R"({"id":"4714","type":"vector","name":"vec","fields":["embedding"],)"
      R"("unique":false,"sparse":true,)"
      R"("params":{"dimension":4,"metric":"cosine","nLists":3,)"
      R"("factory":"IVF3,Flat","trainingIterations":10,)"
      R"("defaultNProbe":2,"numberOfDocsPerCentroid":50},)"
      R"("storedValues":["a","b.c"],"trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack;

  auto restored = restore(dump);
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      dump, toVPack(*restored, Index::Serialize::Inventory).slice()));
}
