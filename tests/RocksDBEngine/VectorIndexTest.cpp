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

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "RocksDBEngine/StorageEngineIndexTest.h"

#include "Basics/AttributeNameParser.h"
#include "Basics/Exceptions.h"
#include "Basics/ResultAssertions.h"
#include "Basics/StaticStrings.h"
#include "Basics/StringUtils.h"
#include "Basics/VelocyPackAssertions.h"
#include "Basics/voc-errors.h"
#include "RocksDBEngine/RocksDBIndex.h"
#include "RocksDBEngine/RocksDBVectorIndex.h"
#include "StorageEngine/PhysicalCollection.h"
#include "VectorIndex/Definition.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/Methods/Indexes.h"
#include "VocBase/Properties/CollectionDescriptor.h"
#include "VocBase/vocbase.h"

#include <faiss/IndexFlat.h>
#include <faiss/IndexIVFFlat.h>
#include <faiss/impl/io.h>
#include <faiss/index_io.h>
#include <velocypack/Builder.h>
#include <velocypack/Collection.h>
#include <velocypack/Iterator.h>
#include <velocypack/String.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace arangodb;
using namespace arangodb::tests;
using namespace arangodb::velocypack;

namespace {

VPackBuilder copyOf(VPackSlice value) {
  VPackBuilder builder;
  builder.add(value);
  return builder;
}

VPackString minimalVectorDefinition() {
  return R"({"type":"vector","fields":["embedding"],)"
         R"("params":{"dimension":2,"metric":"l2"}})"_vpack;
}

VPackString fullVectorDefinition() {
  return R"({"type":"vector","name":"vec","fields":["embedding"],)"
         R"("sparse":true,"estimates":true,"inBackground":true,)"
         R"("parallelism":3,"storedValues":["a","b.c"],)"
         R"("params":{"dimension":4,"metric":"cosine","nLists":3,)"
         R"("factory":"IVF3,Flat","trainingIterations":10,)"
         R"("defaultNProbe":2,"numberOfDocsPerCentroid":50}})"_vpack;
}

VPackString storedDefinition() {
  return R"({"id":"4720","type":"vector","fields":["embedding"],)"
         R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack;
}

VPackBuilder storedWith(std::string_view key, VPackSlice value) {
  VPackBuilder changed;
  {
    VPackObjectBuilder guard(&changed);
    changed.add(key, value);
  }
  return VPackCollection::merge(storedDefinition(), changed.slice(),
                                /*mergeValues*/ false);
}

VPackBuilder storedValuesOf(std::size_t count) {
  VPackBuilder builder;
  {
    VPackArrayBuilder guard(&builder);
    for (std::size_t i = 0; i < count; ++i) {
      builder.add(VPackValue("v" + std::to_string(i)));
    }
  }
  return builder;
}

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

  // fresh objectId has no metadata slot, so trainedData comes from the marker
  VPackBuilder marker;
  {
    VPackObjectBuilder guard(&marker);
    marker.add(VPackObjectIterator(
        R"({"id":"4712","type":"vector","name":"vec",)"
        R"("fields":["embedding"],"objectId":"9000000000000000002",)"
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
  // same call as POST /_api/index and the DB server's EnsureIndex
  Result ensure(VPackSlice definition, VPackBuilder& output,
                bool create = true) {
    return methods::Indexes::ensureIndex(*_collection, definition, create,
                                         output)
        .waitAndGet();
  }

  Result ensureFails(VPackSlice definition) {
    VPackBuilder output;
    return ensure(definition, output);
  }

  std::shared_ptr<Index> ensureCreated(VPackSlice definition) {
    VPackBuilder output;
    auto const res = ensure(definition, output);
    EXPECT_TRUE(IsOk(res));
    if (res.fail()) {
      return nullptr;
    }
    EXPECT_TRUE(output.slice().get("isNewlyCreated").isTrue());
    return indexOf(output.slice());
  }

  // the handle comes back as "<collection>/<id>"
  std::shared_ptr<Index> indexOf(VPackSlice output) {
    auto const handle = output.get(StaticStrings::IndexId).stringView();
    return _collection->lookupIndex(IndexId{
        basics::StringUtils::uint64(handle.substr(handle.find('/') + 1))});
  }

  // startup under _collection's id, since markers may carry its objectIds
  std::shared_ptr<Index> loadIndex(VPackSlice marker) {
    VPackBuilder stored;
    {
      VPackObjectBuilder guard(&stored);
      stored.add(StaticStrings::Id,
                 VPackValue(std::to_string(_collection->id().id())));
      stored.add(StaticStrings::DataSourceName,
                 VPackValue(_collection->name()));
      VPackArrayBuilder indexes(&stored, StaticStrings::Indexes);
      stored.add(R"({"id":"0","type":"primary","fields":["_key"]})"_vpack);
      stored.add(marker);
    }
    auto const& loaded = _loaded.emplace_back(_database->createCollectionObject(
        CollectionDescriptor::fromVelocyPack(stored.slice()),
        /*isAStub*/ false));
    for (auto const& index : loaded->getPhysical()->getAllIndexes()) {
      if (index->type() == IndexType::Vector) {
        return index;
      }
    }
    return nullptr;
  }

  // same call as a single server restore
  std::shared_ptr<Index> restore(VPackSlice dump) {
    bool created = false;
    auto index = restoreTarget()
                     .getPhysical()
                     ->createIndex(dump, /*restore*/ true, created)
                     .waitAndGet();
    EXPECT_TRUE(created);
    return index;
  }

  Result restoreFails(VPackSlice dump) {
    return basics::catchVoidToResult([&] {
      bool created = false;
      std::ignore = restoreTarget()
                        .getPhysical()
                        ->createIndex(dump, /*restore*/ true, created)
                        .waitAndGet();
    });
  }

  LogicalCollection& restoreTarget() {
    return *_restored.emplace_back(makeCollection(
        *_database, "restored" + std::to_string(_restored.size())));
  }

  void TearDown() override {
    _loaded.clear();
    _restored.clear();
    StorageEngineIndexTest::TearDown();
  }

  std::vector<std::shared_ptr<LogicalCollection>> _loaded;
  std::vector<std::shared_ptr<LogicalCollection>> _restored;
};

TEST_F(StorageEngineVectorIndexTest, MinimalDefinitionSerializesWithDefaults) {
  auto index = ensureCreated(minimalVectorDefinition());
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
  auto index = ensureCreated(fullVectorDefinition());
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
  auto index = ensureCreated(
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
    auto index = ensureCreated(definition);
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
  // as 3.12.9 wrote it, fix the reader rather than this literal
  auto index = loadIndex(
      R"({"id":"4711","type":"vector","name":"vec","fields":["embedding"],)"
      R"("objectId":"9000000000000000001","unique":false,"sparse":false,)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
      R"("trainingIterations":25,"defaultNProbe":1},)"
      R"("trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack);
  ASSERT_NE(index, nullptr);

  EXPECT_TRUE(EqualsVPack(
      R"({"id":"4711","type":"vector","name":"vec","fields":["embedding"],)"
      R"("objectId":"9000000000000000001","unique":false,"sparse":false,)"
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
  EXPECT_TRUE(EqualsVPack(
      R"({"id":"4712","type":"vector","name":"vec","fields":["embedding"],)"
      R"("objectId":"9000000000000000002","unique":false,"sparse":false,)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
      R"("trainingIterations":25,"defaultNProbe":1,)"
      R"("numberOfDocsPerCentroid":100},)"
      R"("trainingState":"ready","resolvedNLists":1})"_vpack,
      out.slice()));

  // trainedData is never written back, so its own marker reloads untrained
  auto reloaded = loadIndex(out.slice());
  ASSERT_NE(reloaded, nullptr);
  EXPECT_EQ(stringAt(toVPack(*reloaded, Index::Serialize::Basics).slice(),
                     StaticStrings::IndexTrainingState),
            StaticStrings::IndexTrainingStateUnusable);
}

TEST_F(StorageEngineVectorIndexTest, FormatVersionIsV1OnlyForPreMigration) {
  // not serialized, yet it decides how entries are decoded
  auto fresh = ensureCreated(minimalVectorDefinition());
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
  auto index = ensureCreated(
      R"({"type":"vector","fields":["embedding"],"storedValues":["b.c","a"],)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack);
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(storedValuePaths(*index), expectedPaths);

  auto marker = toVPack(*index, Index::Serialize::Internals);
  EXPECT_TRUE(EqualsVPack(
      expected, marker.slice().get(StaticStrings::IndexStoredValues)));

  auto reloaded = loadIndex(marker.slice());
  ASSERT_NE(reloaded, nullptr);
  EXPECT_EQ(storedValuePaths(*reloaded), expectedPaths);
  EXPECT_TRUE(
      EqualsVPack(expected, toVPack(*reloaded, Index::Serialize::Internals)
                                .slice()
                                .get(StaticStrings::IndexStoredValues)));
}

TEST_F(StorageEngineVectorIndexTest,
       MatchesDefinitionComparesFieldsFlagsAndParams) {
  auto index = ensureCreated(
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
  auto index = ensureCreated(definition);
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
  // only a string id is compared
  EXPECT_FALSE(index->matchesDefinition(
      withId(definition, VPackValue(index->id().id())).slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       EnsuringMatchingDefinitionReturnsExistingIndex) {
  auto index = ensureCreated(
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack);
  ASSERT_NE(index, nullptr);

  VPackBuilder output;
  ASSERT_TRUE(
      IsOk(ensure(R"({"type":"vector","name":"other","fields":["embedding"],)"
                  R"("storedValues":["x"],)"
                  R"("params":{"dimension":2,"metric":"l2","nLists":1}})"_vpack,
                  output)));

  EXPECT_TRUE(output.slice().get("isNewlyCreated").isFalse());
  auto existing = indexOf(output.slice());
  ASSERT_NE(existing, nullptr);
  EXPECT_EQ(existing->id(), index->id());
}

TEST_F(StorageEngineVectorIndexTest, LookupFindsOnlyAnExistingIndex) {
  VPackBuilder missing;
  EXPECT_TRUE(
      IsError(ensure(minimalVectorDefinition(), missing, /*create*/ false),
              TRI_ERROR_ARANGO_INDEX_NOT_FOUND));

  auto index = ensureCreated(minimalVectorDefinition());
  ASSERT_NE(index, nullptr);
  VPackBuilder found;
  ASSERT_TRUE(IsOk(ensure(minimalVectorDefinition(), found, /*create*/ false)));
  EXPECT_TRUE(found.slice().get("isNewlyCreated").isFalse());
  auto existing = indexOf(found.slice());
  ASSERT_NE(existing, nullptr);
  EXPECT_EQ(existing->id(), index->id());
}

TEST_F(StorageEngineVectorIndexTest, EnsureKeepsAGivenId) {
  // DB servers create shard indexes under their Plan id
  auto index = ensureCreated(
      withId(minimalVectorDefinition(), VPackValue("4712")).slice());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->id(), IndexId{4712});
}

TEST_F(StorageEngineVectorIndexTest, DumpRestoresToTheSameDefinition) {
  auto index = ensureCreated(fullVectorDefinition());
  ASSERT_NE(index, nullptr);
  auto dump = toVPack(*index, Index::Serialize::Inventory);

  auto restored = restore(dump.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      dump.slice(), toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest, FrozenDumpRestores) {
  // fix the reader rather than this literal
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

TEST_F(StorageEngineVectorIndexTest, TrainedDumpRestoresUntrained) {
  // dumps carry no trained data
  auto restored = restore(
      R"({"id":"4716","type":"vector","name":"vec","fields":["embedding"],)"
      R"("unique":false,"sparse":false,)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
      R"("trainingIterations":25,"defaultNProbe":1,)"
      R"("numberOfDocsPerCentroid":100},)"
      R"("trainingState":"ready","resolvedNLists":1})"_vpack);
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      R"({"id":"4716","type":"vector","name":"vec","fields":["embedding"],)"
      R"("unique":false,"sparse":false,)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
      R"("trainingIterations":25,"defaultNProbe":1,)"
      R"("numberOfDocsPerCentroid":100},)"
      R"("trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack,
      toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       ConflictingFactoryStringIsRejectedOnlyOnCreate) {
  auto const res = ensureFails(
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"l2","factory":"IVF4,Flat"}})"_vpack);
  EXPECT_TRUE(IsError(res, TRI_ERROR_BAD_PARAMETER));
  EXPECT_EQ(res.errorMessage(),
            "The factory string 'IVF4,Flat' fixes nLists, which conflicts with "
            "a scaling nLists specification; give a fixed nLists or use "
            "'IVF{}'");

  // written by 3.12.10 and 3.12.11, which had no such check
  auto const marker =
      R"({"id":"4715","type":"vector","name":"vec","fields":["embedding"],)"
      R"("objectId":"9000000000000000003","unique":false,"sparse":false,)"
      R"("params":{"dimension":2,"metric":"l2",)"
      R"("nLists":{"strategy":"autoSqrt","multiplier":4,"minNLists":2,)"
      R"("tiers":[{"threshold":1000000,"fixedValue":16384},)"
      R"({"threshold":10000000,"fixedValue":65536},)"
      R"({"threshold":300000000,"fixedValue":131072}]},)"
      R"("factory":"IVF4,Flat","trainingIterations":25,"defaultNProbe":1,)"
      R"("numberOfDocsPerCentroid":100},)"
      R"("trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack;

  auto loaded = loadIndex(marker);
  ASSERT_NE(loaded, nullptr);
  EXPECT_TRUE(EqualsVPack(
      marker, toVPack(*loaded, Index::Serialize::Internals).slice()));

  // dumps carry no objectId
  auto const dump = withoutKeys(marker, {StaticStrings::ObjectId});
  auto restored = restore(dump.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      dump.slice(), toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest, StartupAndRestoreKeepWhatWasStored) {
  struct Case {
    std::string_view key;
    VPackBuilder stored;
    VPackBuilder loaded;
  };
  std::vector<Case> const cases{
      {StaticStrings::IndexUnique, copyOf(R"(true)"_vpack),
       copyOf(R"(true)"_vpack)},
      {StaticStrings::IndexFields, copyOf(R"([])"_vpack),
       copyOf(R"([])"_vpack)},
      {StaticStrings::IndexFields, copyOf(R"(["a","b"])"_vpack),
       copyOf(R"(["a","b"])"_vpack)},
      {StaticStrings::IndexStoredValues, storedValuesOf(33),
       storedValuesOf(33)},
      {StaticStrings::IndexStoredValues, copyOf(R"(["a","a"])"_vpack),
       copyOf(R"(["a","a"])"_vpack)},
      // persistent indexes reject this overlap
      {StaticStrings::IndexStoredValues, copyOf(R"(["embedding"])"_vpack),
       copyOf(R"(["embedding"])"_vpack)},
      {StaticStrings::IndexStoredValues, copyOf(R"(["_id"])"_vpack),
       copyOf(R"(["_id"])"_vpack)},
      // create only checks the factory since 3.12.12
      {"params",
       copyOf(R"({"dimension":2,"metric":"l2","nLists":3,)"
              R"("factory":"IVF3,Random"})"_vpack),
       copyOf(R"({"dimension":2,"metric":"l2","nLists":3,)"
              R"("factory":"IVF3,Random","trainingIterations":25,)"
              R"("defaultNProbe":1,"numberOfDocsPerCentroid":100})"_vpack)},
  };

  for (auto const& c : cases) {
    auto const stored = storedWith(c.key, c.stored.slice());
    SCOPED_TRACE(stored.toJson());

    auto loaded = loadIndex(stored.slice());
    ASSERT_NE(loaded, nullptr);
    EXPECT_TRUE(EqualsVPack(
        c.loaded.slice(),
        toVPack(*loaded, Index::Serialize::Internals).slice().get(c.key)));

    auto restored = restore(stored.slice());
    ASSERT_NE(restored, nullptr);
    EXPECT_TRUE(EqualsVPack(
        c.loaded.slice(),
        toVPack(*restored, Index::Serialize::Inventory).slice().get(c.key)));
  }
}

TEST_F(StorageEngineVectorIndexTest, StartupAndRestoreDropUnknownAttributes) {
  auto const stored = storedWith("foo", R"({"bar":1})"_vpack);

  auto loaded = loadIndex(stored.slice());
  ASSERT_NE(loaded, nullptr);
  EXPECT_FALSE(
      toVPack(*loaded, Index::Serialize::Internals).slice().hasKey("foo"));

  auto restored = restore(stored.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_FALSE(
      toVPack(*restored, Index::Serialize::Inventory).slice().hasKey("foo"));
}

TEST_F(StorageEngineVectorIndexTest, IdFieldIsSkippedAtStartupButRestored) {
  auto const stored =
      storedWith(StaticStrings::IndexFields, R"(["_id"])"_vpack);

  // startup checks the fields before the factory, restore does not
  EXPECT_EQ(loadIndex(stored.slice()), nullptr);

  auto restored = restore(stored.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(R"(["_id"])"_vpack,
                          toVPack(*restored, Index::Serialize::Inventory)
                              .slice()
                              .get(StaticStrings::IndexFields)));
}

TEST_F(StorageEngineVectorIndexTest, StartupSkipsAndRestoreRejectsUnparseable) {
  struct Case {
    VPackBuilder stored;
    // unset when the wording depends on how the parse is built
    std::optional<std::string_view> message;
  };
  std::vector<Case> const cases{
      {withoutKeys(storedDefinition(), {StaticStrings::IndexId}),
       "cannot restore index without index identifier"},
      {storedWith(StaticStrings::IndexFields, R"(["embedding[*]"])"_vpack),
       "cannot use [*] expansion for this type of index"},
      {storedWith(StaticStrings::IndexFields, R"([1])"_vpack), std::nullopt},
      {storedWith(StaticStrings::IndexStoredValues, R"(["a[*]"])"_vpack),
       "cannot use [*] expansion for this type of index"},
      {withoutKeys(storedDefinition(), {"params"}), std::nullopt},
      {storedWith("params",
                  R"({"dimension":0,"metric":"l2","nLists":1})"_vpack),
       "Dimension must be greater than 0!"},
      {storedWith(
           "params",
           R"({"dimension":2,"metric":"l2","nLists":1,"nProbe":1})"_vpack),
       "Found unexpected attribute 'nProbe'"},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.stored.toJson());
    EXPECT_EQ(loadIndex(c.stored.slice()), nullptr);

    auto const res = restoreFails(c.stored.slice());
    EXPECT_TRUE(IsError(res, TRI_ERROR_ARANGO_INDEX_CREATION_FAILED));
    if (c.message.has_value()) {
      EXPECT_THAT(std::string{res.errorMessage()},
                  ::testing::HasSubstr(std::string{*c.message}));
    }
  }
}
