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
#include "Basics/VelocyPackAssertions.h"
#include "Basics/VelocyPackHelper.h"
#include "Basics/voc-errors.h"
#include "RocksDBEngine/RocksDBColumnFamilyManager.h"
#include "RocksDBEngine/RocksDBVectorIndex.h"
#include "StorageEngine/PhysicalCollection.h"
#include "VectorIndex/Definition.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"
#include "VocBase/LogicalCollection.h"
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
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace arangodb::tests {

using velocypack::operator""_vpack;

namespace {

VPackString minimalVectorDefinition() {
  return R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 2, "metric": "l2"}
  })"_vpack;
}

VPackString fullVectorDefinition() {
  return R"({
    "type": "vector",
    "name": "vec",
    "fields": ["embedding"],
    "sparse": true,
    "estimates": true,
    "inBackground": true,
    "parallelism": 3,
    "storedValues": ["a", "b.c"],
    "params": {
      "dimension": 4,
      "metric": "cosine",
      "nLists": 3,
      "factory": "IVF3,Flat",
      "trainingIterations": 10,
      "defaultNProbe": 2,
      "numberOfDocsPerCentroid": 50
    }
  })"_vpack;
}

VPackString storedDefinition() {
  return R"({
    "id": "4720",
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack;
}

template<typename Value>
VPackBuilder withKey(VPackSlice definition, std::string_view key,
                     Value const& value) {
  VPackBuilder changed;
  {
    VPackObjectBuilder guard(&changed);
    changed.add(key, value);
  }
  return VPackCollection::merge(definition, changed.slice(),
                                /*mergeValues*/ false);
}

VPackBuilder storedWith(std::string_view key, VPackSlice value) {
  return withKey(storedDefinition(), key, value);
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

template<typename... Flags>
VPackBuilder toVPack(Index const& index, Flags... flags) {
  VPackBuilder builder;
  index.toVelocyPack(builder, Index::makeFlags(flags...));
  return builder;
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

RocksDBVectorIndex const& asVector(Index const& index) {
  return dynamic_cast<RocksDBVectorIndex const&>(index);
}

vector::FormatVersion formatVersionOf(Index const& index) {
  return asVector(index).formatVersion();
}

std::size_t trainingThresholdOf(Index const& index) {
  return asVector(index).trainingThreshold();
}

bool usesVectorColumnFamily(Index const& index) {
  return asVector(index).columnFamily() ==
         RocksDBColumnFamilyManager::get(
             RocksDBColumnFamilyManager::Family::VectorIndex);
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
        R"({
          "id": "4712",
          "type": "vector",
          "name": "vec",
          "fields": ["embedding"],
          "objectId": "9000000000000000002",
          "unique": false,
          "sparse": false,
          "params": {"dimension": 2, "metric": "l2", "nLists": 1}
        })"_vpack));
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
  // reuses _collection's id and objectIds, dropping a copy unmaps the original
  std::shared_ptr<Index> loadIndex(VPackSlice marker) {
    VPackBuilder stored;
    {
      VPackObjectBuilder guard(&stored);
      stored.add(StaticStrings::Id,
                 VPackValue(std::to_string(_collection->id().id())));
      stored.add(StaticStrings::DataSourceName,
                 VPackValue(_collection->name()));
      VPackArrayBuilder indexes(&stored, StaticStrings::Indexes);
      stored.add(R"({"id": "0", "type": "primary", "fields": ["_key"]})"_vpack);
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
    auto index = freshCollection()
                     .getPhysical()
                     ->createIndex(dump, /*restore*/ true, created)
                     .waitAndGet();
    EXPECT_TRUE(created);
    return index;
  }

  Result restoreFails(VPackSlice dump) {
    return basics::catchVoidToResult([&] {
      bool created = false;
      std::ignore = freshCollection()
                        .getPhysical()
                        ->createIndex(dump, /*restore*/ true, created)
                        .waitAndGet();
    });
  }

  LogicalCollection& freshCollection() {
    return *_fresh.emplace_back(
        makeCollection(*_database, "fresh" + std::to_string(_fresh.size())));
  }

  void TearDown() override {
    _loaded.clear();
    _fresh.clear();
    StorageEngineIndexTest::TearDown();
  }

  std::vector<std::shared_ptr<LogicalCollection>> _loaded;
  std::vector<std::shared_ptr<LogicalCollection>> _fresh;
};

TEST_F(StorageEngineVectorIndexTest, MinimalDefinitionSerializesWithDefaults) {
  auto index = makeIndex(minimalVectorDefinition());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->type(), IndexType::Vector);
  EXPECT_EQ(trainingThresholdOf(*index), 2U);
  EXPECT_TRUE(usesVectorColumnFamily(*index));

  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_EQ(basics::VelocyPackHelper::getStringView(out.slice(),
                                                    StaticStrings::IndexId, ""),
            std::to_string(index->id().id()));
  EXPECT_TRUE(basics::VelocyPackHelper::getStringView(
                  out.slice(), StaticStrings::IndexName, "")
                  .starts_with("idx_"));
  EXPECT_TRUE(EqualsVPack(
      R"({
        "type": "vector",
        "fields": ["embedding"],
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": {
            "strategy": "autoSqrt",
            "multiplier": 4,
            "minNLists": 2,
            "tiers": [
              {"threshold": 1000000, "fixedValue": 16384},
              {"threshold": 10000000, "fixedValue": 65536},
              {"threshold": 300000000, "fixedValue": 131072}
            ]
          },
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        },
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack,
      withoutKeys(out.slice(),
                  {StaticStrings::IndexId, StaticStrings::IndexName})
          .slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       DefinitionWithEveryOptionKeepsOnlyPersistedOnes) {
  auto index = makeIndex(fullVectorDefinition());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(trainingThresholdOf(*index), 3U);

  // estimates, inBackground and parallelism aren't persisted
  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_TRUE(EqualsVPack(
      R"({
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "unique": false,
        "sparse": true,
        "params": {
          "dimension": 4,
          "metric": "cosine",
          "nLists": 3,
          "factory": "IVF3,Flat",
          "trainingIterations": 10,
          "defaultNProbe": 2,
          "numberOfDocsPerCentroid": 50
        },
        "storedValues": ["a", "b.c"],
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack,
      withoutKeys(out.slice(), {StaticStrings::IndexId}).slice()));
}

TEST_F(StorageEngineVectorIndexTest, ScalingNListsSerializesWithDefaultTiers) {
  auto index = makeIndex(
      R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "innerProduct",
          "nLists": {"strategy": "autoSqrt", "multiplier": 2, "minNLists": 5},
          "factory": "IVF{},Flat"
        }
      })"_vpack);
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(trainingThresholdOf(*index), 5U);

  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_TRUE(EqualsVPack(
      R"({
        "dimension": 2,
        "metric": "innerProduct",
        "nLists": {
          "strategy": "autoSqrt",
          "multiplier": 2,
          "minNLists": 5,
          "tiers": [
            {"threshold": 1000000, "fixedValue": 16384},
            {"threshold": 10000000, "fixedValue": 65536},
            {"threshold": 300000000, "fixedValue": 131072}
          ]
        },
        "factory": "IVF{},Flat",
        "trainingIterations": 25,
        "defaultNProbe": 1,
        "numberOfDocsPerCentroid": 100
      })"_vpack,
      out.slice().get("params")));
}

TEST_F(StorageEngineVectorIndexTest, InternalsMarkerRoundTripsThroughReload) {
  for (auto const& definition :
       {minimalVectorDefinition(), fullVectorDefinition()}) {
    SCOPED_TRACE(definition.slice().toJson());
    auto index = makeIndex(definition);
    ASSERT_NE(index, nullptr);

    auto marker = toVPack(*index, Index::Serialize::Internals);
    EXPECT_EQ(basics::VelocyPackHelper::getStringView(
                  marker.slice(), StaticStrings::ObjectId, ""),
              std::to_string(asVector(*index).objectId()));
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
      R"({
        "id": "4711",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "objectId": "9000000000000000001",
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1
        },
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack);
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(trainingThresholdOf(*index), 1U);
  EXPECT_TRUE(usesVectorColumnFamily(*index));

  EXPECT_TRUE(EqualsVPack(
      R"({
        "id": "4711",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "objectId": "9000000000000000001",
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        },
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack,
      toVPack(*index, Index::Serialize::Internals).slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       PreMigrationMarkerLoadsTrainedDataFromDefinition) {
  auto index = loadIndex(preMigrationMarker().slice());
  ASSERT_NE(index, nullptr);
  auto out = toVPack(*index, Index::Serialize::Internals);
  EXPECT_TRUE(EqualsVPack(
      R"({
        "id": "4712",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "objectId": "9000000000000000002",
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        },
        "trainingState": "ready",
        "resolvedNLists": 1
      })"_vpack,
      out.slice()));

  // current behavior, not intent: trainedData is never written back
  auto reloaded = loadIndex(out.slice());
  ASSERT_NE(reloaded, nullptr);
  EXPECT_EQ(basics::VelocyPackHelper::getStringView(
                toVPack(*reloaded, Index::Serialize::Basics).slice(),
                StaticStrings::IndexTrainingState, ""),
            StaticStrings::IndexTrainingStateUnusable);
}

TEST_F(StorageEngineVectorIndexTest, FormatVersionIsV1OnlyForPreMigration) {
  // not serialized, yet it decides how entries are decoded
  auto fresh = makeIndex(minimalVectorDefinition());
  ASSERT_NE(fresh, nullptr);
  EXPECT_EQ(formatVersionOf(*fresh), vector::kCurrentVectorIndexFormatVersion);

  auto withoutTrainedData = loadIndex(storedDefinition());
  ASSERT_NE(withoutTrainedData, nullptr);
  EXPECT_EQ(formatVersionOf(*withoutTrainedData),
            vector::kCurrentVectorIndexFormatVersion);

  auto preMigration = loadIndex(preMigrationMarker().slice());
  ASSERT_NE(preMigration, nullptr);
  EXPECT_EQ(formatVersionOf(*preMigration), vector::FormatVersion::kV1);
}

TEST_F(StorageEngineVectorIndexTest, StoredValuesKeepTheirOrderThroughReload) {
  // entries keep the values by position, a reorder would misread them
  auto const expected = R"(["b.c", "a"])"_vpack;
  std::vector<std::string> const expectedPaths{"b.c", "a"};
  auto index = makeIndex(
      R"({
        "type": "vector",
        "fields": ["embedding"],
        "storedValues": ["b.c", "a"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack);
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
  auto index = makeIndex(R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack);
  ASSERT_NE(index, nullptr);

  struct Case {
    VPackString definition;
    bool matches;
  };
  std::vector<Case> const cases{
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       true},
      // params are compared after parsing, so explicit defaults match
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        }
      })"_vpack,
       true},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "name": "other",
        "sparse": false,
        "unique": false,
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       true},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "storedValues": ["x"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       true},
      {R"({
        "type": "vector",
        "fields": ["other"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "sparse": true,
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "unique": true,
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 3, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 2, "metric": "cosine", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 2}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 2, "metric": "l2"}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 10
        }
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "defaultNProbe": 2
        }
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "numberOfDocsPerCentroid": 50
        }
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "factory": "IVF1,Flat"
        }
      })"_vpack,
       false},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    EXPECT_EQ(index->matchesDefinition(c.definition), c.matches);
  }

  EXPECT_TRUE(
      IsError(basics::catchVoidToResult([&] {
                std::ignore = index->matchesDefinition(
                    R"({"type": "vector", "fields": ["embedding"]})"_vpack);
              }),
              TRI_ERROR_DESERIALIZE));
}

TEST_F(StorageEngineVectorIndexTest,
       MatchesDefinitionShortCircuitsOnIdButStillComparesParams) {
  auto const definition =
      R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack;
  auto index = makeIndex(definition);
  ASSERT_NE(index, nullptr);
  auto const id = std::to_string(index->id().id());
  auto const otherId = std::to_string(index->id().id() + 1);
  auto const otherFields = R"({
    "type": "vector",
    "fields": ["other"],
    "sparse": true,
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack;
  auto const otherParams = R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 3, "metric": "l2", "nLists": 1}
  })"_vpack;

  EXPECT_TRUE(index->matchesDefinition(
      withKey(otherFields, StaticStrings::IndexId, VPackValue(id)).slice()));
  EXPECT_FALSE(index->matchesDefinition(
      withKey(otherParams, StaticStrings::IndexId, VPackValue(id)).slice()));
  EXPECT_FALSE(index->matchesDefinition(
      withKey(definition, StaticStrings::IndexId, VPackValue(otherId))
          .slice()));
  // only a string id is compared
  EXPECT_FALSE(index->matchesDefinition(
      withKey(definition, StaticStrings::IndexId, VPackValue(index->id().id()))
          .slice()));
}

TEST_F(StorageEngineVectorIndexTest,
       CreatingMatchingDefinitionReturnsExistingIndex) {
  auto index = makeIndex(R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack);
  ASSERT_NE(index, nullptr);

  auto const matching = R"({
    "type": "vector",
    "name": "other",
    "fields": ["embedding"],
    "storedValues": ["x"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack;
  bool created = true;
  auto existing = _collection->createIndex(matching, created).waitAndGet();
  EXPECT_FALSE(created);
  ASSERT_NE(existing, nullptr);
  EXPECT_EQ(existing->id(), index->id());
}

TEST_F(StorageEngineVectorIndexTest, BadParamsErrorDependsOnMatchingIndex) {
  auto const badParams = R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 0, "metric": "l2", "nLists": 1}
  })"_vpack;
  auto const create = [&] {
    return basics::catchVoidToResult([&] {
      bool created = false;
      std::ignore = _collection->createIndex(badParams, created).waitAndGet();
    });
  };
  auto const message =
      ::testing::HasSubstr("Dimension must be greater than 0!");

  auto const otherFieldsDefinition = R"({
    "type": "vector",
    "fields": ["other"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack;
  ASSERT_NE(makeIndex(otherFieldsDefinition), nullptr);
  auto const otherFields = create();
  EXPECT_TRUE(IsError(otherFields, TRI_ERROR_ARANGO_INDEX_CREATION_FAILED));
  EXPECT_THAT(std::string{otherFields.errorMessage()}, message);

  // findIndex parses params only if the rest matches
  ASSERT_NE(makeIndex(minimalVectorDefinition()), nullptr);
  auto const sameFields = create();
  EXPECT_TRUE(IsError(sameFields, TRI_ERROR_DESERIALIZE));
  EXPECT_THAT(std::string{sameFields.errorMessage()}, message);
}

TEST_F(StorageEngineVectorIndexTest, ConflictingNameOrIdIsRejected) {
  auto index = makeIndex(R"({
    "type": "vector",
    "name": "vec",
    "fields": ["embedding"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack);
  ASSERT_NE(index, nullptr);

  auto const sameName = R"({
    "type": "vector",
    "name": "vec",
    "fields": ["other"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack;
  auto const otherParams = R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 3, "metric": "l2", "nLists": 1}
  })"_vpack;
  std::vector<VPackBuilder> const conflicting{
      VPackBuilder(sameName),
      withKey(otherParams, StaticStrings::IndexId,
              VPackValue(std::to_string(index->id().id())))};

  for (auto const& definition : conflicting) {
    SCOPED_TRACE(definition.toJson());
    EXPECT_TRUE(IsError(
        basics::catchVoidToResult([&] {
          bool created = false;
          std::ignore = _collection->createIndex(definition.slice(), created)
                            .waitAndGet();
        }),
        TRI_ERROR_ARANGO_DUPLICATE_IDENTIFIER));
  }
}

TEST_F(StorageEngineVectorIndexTest, CatalogEqualComparesPlanWithLocalIndex) {
  auto index = makeIndex(R"({
    "type": "vector",
    "fields": ["embedding"],
    "params": {"dimension": 2, "metric": "l2", "nLists": 1}
  })"_vpack);
  ASSERT_NE(index, nullptr);
  auto const local = toVPack(*index, Index::Serialize::Internals,
                             Index::Serialize::Maintenance);

  struct Case {
    VPackString plan;
    bool equal;
  };
  std::vector<Case> const cases{
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       true},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        }
      })"_vpack,
       true},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "storedValues": ["x"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       true},
      {R"({
        "type": "vector",
        "fields": ["other"],
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "sparse": true,
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "unique": true,
        "params": {"dimension": 2, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
      {R"({
        "type": "vector",
        "fields": ["embedding"],
        "params": {"dimension": 3, "metric": "l2", "nLists": 1}
      })"_vpack,
       false},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.plan.slice().toJson());
    EXPECT_EQ(Index::compare(engine().indexTypeCatalog(), c.plan.slice(),
                             local.slice(), _database->name()),
              c.equal);
  }
}

TEST_F(StorageEngineVectorIndexTest, CreateKeepsAGivenId) {
  // DB servers create shard indexes under their Plan id
  auto index = makeIndex(withKey(minimalVectorDefinition(),
                                 StaticStrings::IndexId, VPackValue("4712"))
                             .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->id(), IndexId{4712});
}

TEST_F(StorageEngineVectorIndexTest, FrozenDumpRestores) {
  auto const dump =
      R"({
        "id": "4714",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "unique": false,
        "sparse": true,
        "params": {
          "dimension": 4,
          "metric": "cosine",
          "nLists": 3,
          "factory": "IVF3,Flat",
          "trainingIterations": 10,
          "defaultNProbe": 2,
          "numberOfDocsPerCentroid": 50
        },
        "storedValues": ["a", "b.c"],
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack;

  auto restored = restore(dump);
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(trainingThresholdOf(*restored), 3U);
  EXPECT_TRUE(usesVectorColumnFamily(*restored));
  EXPECT_TRUE(EqualsVPack(
      dump, toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest, TrainedDumpRestoresUntrained) {
  // dumps carry no trained data
  auto restored = restore(
      R"({
        "id": "4716",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        },
        "trainingState": "ready",
        "resolvedNLists": 1
      })"_vpack);
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      R"({
        "id": "4716",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": 1,
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        },
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack,
      toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest, ConflictingFactoryStringLoadsAndRestores) {
  // written by 3.12.10 and 3.12.11, which didn't check the factory string
  auto const marker =
      R"({
        "id": "4715",
        "type": "vector",
        "name": "vec",
        "fields": ["embedding"],
        "objectId": "9000000000000000003",
        "unique": false,
        "sparse": false,
        "params": {
          "dimension": 2,
          "metric": "l2",
          "nLists": {
            "strategy": "autoSqrt",
            "multiplier": 4,
            "minNLists": 2,
            "tiers": [
              {"threshold": 1000000, "fixedValue": 16384},
              {"threshold": 10000000, "fixedValue": 65536},
              {"threshold": 300000000, "fixedValue": 131072}
            ]
          },
          "factory": "IVF4,Flat",
          "trainingIterations": 25,
          "defaultNProbe": 1,
          "numberOfDocsPerCentroid": 100
        },
        "trainingState": "unusable",
        "errorMessage": "not enough training data for vector index"
      })"_vpack;

  auto loaded = loadIndex(marker);
  ASSERT_NE(loaded, nullptr);
  EXPECT_TRUE(EqualsVPack(
      marker, toVPack(*loaded, Index::Serialize::Internals).slice()));

  auto const dump = withoutKeys(marker, {StaticStrings::ObjectId});
  auto restored = restore(dump.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(
      dump.slice(), toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineVectorIndexTest, StartupRestoreAndCreateKeepWhatWasStored) {
  struct Case {
    std::string_view key;
    VPackBuilder stored;
    VPackBuilder loaded;
  };
  auto const randomFactory = R"({
    "dimension": 2,
    "metric": "l2",
    "nLists": 3,
    "factory": "IVF3,Random"
  })"_vpack;
  auto const randomFactoryWithDefaults = R"({
    "dimension": 2,
    "metric": "l2",
    "nLists": 3,
    "factory": "IVF3,Random",
    "trainingIterations": 25,
    "defaultNProbe": 1,
    "numberOfDocsPerCentroid": 100
  })"_vpack;
  std::vector<Case> const cases{
      // users can store these
      {StaticStrings::IndexStoredValues, VPackBuilder(R"(["embedding"])"_vpack),
       VPackBuilder(R"(["embedding"])"_vpack)},
      {StaticStrings::IndexStoredValues, VPackBuilder(R"(["_id"])"_vpack),
       VPackBuilder(R"(["_id"])"_vpack)},
      // ensureIndex only checks the factory since 3.12.12
      {"params", VPackBuilder(randomFactory),
       VPackBuilder(randomFactoryWithDefaults)},
      // only ensureIndex rejects these
      {StaticStrings::IndexUnique, VPackBuilder(R"(true)"_vpack),
       VPackBuilder(R"(true)"_vpack)},
      {StaticStrings::IndexFields, VPackBuilder(R"([])"_vpack),
       VPackBuilder(R"([])"_vpack)},
      {StaticStrings::IndexFields, VPackBuilder(R"(["a", "b"])"_vpack),
       VPackBuilder(R"(["a", "b"])"_vpack)},
      {StaticStrings::IndexStoredValues, storedValuesOf(33),
       storedValuesOf(33)},
      {StaticStrings::IndexStoredValues, VPackBuilder(R"(["a", "a"])"_vpack),
       VPackBuilder(R"(["a", "a"])"_vpack)},
  };

  for (auto const& c : cases) {
    auto const stored = storedWith(c.key, c.stored.slice());
    SCOPED_TRACE(stored.toJson());

    auto const expectKept = [&](std::string_view path,
                                std::shared_ptr<Index> const& index,
                                Index::Serialize flag) {
      SCOPED_TRACE(path);
      ASSERT_NE(index, nullptr);
      EXPECT_TRUE(EqualsVPack(c.loaded.slice(),
                              toVPack(*index, flag).slice().get(c.key)));
    };

    expectKept("startup", loadIndex(stored.slice()),
               Index::Serialize::Internals);
    EXPECT_NO_THROW(expectKept("restore", restore(stored.slice()),
                               Index::Serialize::Inventory));
    bool created = false;
    EXPECT_NO_THROW(expectKept(
        "create",
        freshCollection().createIndex(stored.slice(), created).waitAndGet(),
        Index::Serialize::Inventory));
    EXPECT_TRUE(created);
  }
}

TEST_F(StorageEngineVectorIndexTest, StartupAndRestoreDropUnknownAttributes) {
  auto const stored = storedWith("foo", R"({"bar": 1})"_vpack);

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
  ASSERT_NE(loadIndex(storedDefinition()), nullptr);
  ASSERT_NE(restore(storedDefinition()), nullptr);

  auto const stored =
      storedWith(StaticStrings::IndexFields, R"(["_id"])"_vpack);

  // startup checks the fields before building the index, restore doesn't
  EXPECT_EQ(loadIndex(stored.slice()), nullptr);

  auto restored = restore(stored.slice());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(EqualsVPack(R"(["_id"])"_vpack,
                          toVPack(*restored, Index::Serialize::Inventory)
                              .slice()
                              .get(StaticStrings::IndexFields)));
}

TEST_F(StorageEngineVectorIndexTest, StartupSkipsAndRestoreRejectsUnparseable) {
  ASSERT_NE(loadIndex(storedDefinition()), nullptr);
  ASSERT_NE(restore(storedDefinition()), nullptr);

  using ::testing::Eq;
  using ::testing::HasSubstr;
  struct Case {
    VPackBuilder stored;
    ::testing::Matcher<std::string> message;
  };
  auto const expansion = Eq("cannot use [*] expansion for this type of index");
  std::vector<Case> const cases{
      {withoutKeys(storedDefinition(), {StaticStrings::IndexId}),
       Eq("cannot restore index without index identifier")},
      {storedWith(StaticStrings::IndexFields, R"(["embedding[*]"])"_vpack),
       expansion},
      {storedWith(StaticStrings::IndexFields, R"(["embedding[0]"])"_vpack),
       expansion},
      {storedWith(StaticStrings::IndexFields, R"(["embedding[*][*]"])"_vpack),
       expansion},
      {storedWith(StaticStrings::IndexFields, R"(["embedding[*"])"_vpack),
       expansion},
      {storedWith(StaticStrings::IndexFields, R"([1])"_vpack),
       Eq("invalid index description")},
      {storedWith(StaticStrings::IndexStoredValues, R"(["a[*]"])"_vpack),
       expansion},
      {storedWith(StaticStrings::IndexStoredValues, R"([1])"_vpack),
       Eq("invalid index description")},
      // wording comes from the inspection library
      {withoutKeys(storedDefinition(), {"params"}), ::testing::_},
      {storedWith("params",
                  R"({"dimension": 0, "metric": "l2", "nLists": 1})"_vpack),
       HasSubstr("Dimension must be greater than 0!")},
      {storedWith("params",
                  R"({"dimension": 2, "metric": "l2", "nLists": 0})"_vpack),
       HasSubstr("nLists must be 1 or greater!")},
      {storedWith("params",
                  R"({
                    "dimension": 2,
                    "metric": "l2",
                    "nLists": 1,
                    "defaultNProbe": 0
                  })"_vpack),
       HasSubstr("defaultNProbe must be 1 or greater!")},
      {storedWith("params",
                  R"({"dimension": 2, "metric": "foo", "nLists": 1})"_vpack),
       HasSubstr("Unknown enum value foo")},
      {storedWith("params",
                  R"({
                    "dimension": 2,
                    "metric": "l2",
                    "nLists": 1,
                    "nProbe": 1
                  })"_vpack),
       HasSubstr("Found unexpected attribute 'nProbe'")},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.stored.toJson());
    EXPECT_EQ(loadIndex(c.stored.slice()), nullptr);

    auto const res = restoreFails(c.stored.slice());
    EXPECT_TRUE(IsError(res, TRI_ERROR_ARANGO_INDEX_CREATION_FAILED));
    EXPECT_THAT(std::string{res.errorMessage()}, c.message);
  }
}

}  // namespace arangodb::tests
