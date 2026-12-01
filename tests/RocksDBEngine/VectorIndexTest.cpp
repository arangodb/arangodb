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

#include "Indexes/VectorIndexTestDefinitions.h"
#include "RocksDBEngine/StorageEngineIndexTest.h"

#include "Basics/AttributeNameParser.h"
#include "Basics/ResultAssertions.h"
#include "Basics/StaticStrings.h"
#include "Basics/StringUtils.h"
#include "Basics/VelocyPackAssertions.h"
#include "Basics/voc-errors.h"
#include "RocksDBEngine/RocksDBIndex.h"
#include "RocksDBEngine/RocksDBIndexFactory.h"
#include "RocksDBEngine/RocksDBVectorIndex.h"
#include "VectorIndex/Definition.h"
#include "VocBase/Methods/Indexes.h"

#include <faiss/IndexFlat.h>
#include <faiss/IndexIVFFlat.h>
#include <faiss/impl/io.h>
#include <faiss/index_io.h>
#include <velocypack/Builder.h>
#include <velocypack/Collection.h>
#include <velocypack/Iterator.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace arangodb;
using namespace arangodb::tests;
using namespace arangodb::velocypack;

namespace {

std::string paramsError(std::string_view reason) {
  return std::string{
      "Error with parsing the `params` attribute in vector index definition: "}
      .append(reason);
}

VPackBuilder withAttribute(VPackSlice definition, std::string_view key,
                           VPackSlice value) {
  VPackBuilder builder;
  {
    VPackObjectBuilder guard(&builder);
    builder.add(VPackObjectIterator(definition));
    builder.add(key, value);
  }
  return builder;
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
  // what POST /_api/index and the DB server's EnsureIndex run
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

TEST_F(StorageEngineVectorIndexTest, InvalidDefinitionsAreRejected) {
  struct Case {
    VPackString definition;
    std::string message;
  };
  std::vector<Case> const cases{
      {R"({"type":"vector","params":{"dimension":2,"metric":"l2"}})"_vpack,
       "invalid number of index attributes"},
      {R"({"type":"vector","fields":["a","b"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "invalid number of index attributes"},
      {R"({"type":"vector","fields":[""],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "index field names must be non-empty strings"},
      {R"({"type":"vector","fields":[{"name":"a"}],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "index field names must be only strings"},
      {R"({"type":"vector","fields":["_id"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "_id attribute cannot be indexed"},
      {R"({"type":"vector","fields":["a[*]"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "cannot use [*] expansion for this type of index"},
      {R"({"type":"vector","fields":["a"],"error":true,)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "bad parameter"},
      {R"({"type":"vector","fields":["a"]})"_vpack,
       paramsError("Expecting type Object")},
      {R"({"type":"vector","fields":["a"],"params":1})"_vpack,
       paramsError("Expecting type Object")},
      {R"({"type":"vector","fields":["a"],"params":{"metric":"l2"}})"_vpack,
       paramsError("Missing required attribute 'dimension'")},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":0,"metric":"l2"}})"_vpack,
       paramsError("Dimension must be greater than 0!")},
      {R"({"type":"vector","fields":["a"],"params":{"dimension":2}})"_vpack,
       paramsError("Missing required attribute 'metric'")},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"manhattan"}})"_vpack,
       paramsError("Unknown enum value manhattan")},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":0}})"_vpack,
       paramsError("nLists must be 1 or greater!")},
      // the spec's own invariant message gets lost in the variant
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":)"
       R"({"strategy":"autoSqrt","multiplier":0,"minNLists":2}}})"_vpack,
       paramsError("Could not find matching inline type")},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"l2","defaultNProbe":0}})"_vpack,
       paramsError("defaultNProbe must be 1 or greater!")},
      {R"({"type":"vector","fields":["a"],"params":)"
       R"({"dimension":2,"metric":"l2","numberOfDocsPerCentroid":0}})"_vpack,
       paramsError("numberOfDocsPerCentroid must be 1 or greater!")},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"l2","nProbe":1}})"_vpack,
       paramsError("Found unexpected attribute 'nProbe'")},
      {R"({"type":"vector","fields":["a"],"unique":true,)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "Vector index cannot be unique"},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"l2","factory":"IVF4,Flat"}})"_vpack,
       "The factory string 'IVF4,Flat' fixes nLists, which conflicts with a "
       "scaling nLists specification; give a fixed nLists or use 'IVF{}'"},
      {R"({"type":"vector","fields":["a"],"params":)"
       R"({"dimension":2,"metric":"l2","nLists":3,"factory":"IVF4,Flat"}})"_vpack,
       "The nLists parameter (3) has to agree with the actual nlists implied "
       "by the factory string 'IVF4,Flat' (which is 4)"},
      {R"({"type":"vector","fields":["a"],)"
       R"("params":{"dimension":2,"metric":"l2","nLists":3,"factory":"Flat"}})"_vpack,
       "Invalid factory string 'Flat': expected an IVF index"},
      {R"({"type":"vector","fields":["a"],"storedValues":"b",)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "when parsing fields for stored values: storedValues must be an "
       "array"},
      {R"({"type":"vector","fields":["a"],"storedValues":[],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "when parsing fields for stored values: invalid number of index "
       "attributes"},
      {R"({"type":"vector","fields":["a"],"storedValues":["b","b"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "when parsing fields for stored values: duplicate attribute name in "
       "index fields list"},
      // thrown by the attribute parser, so no stored-values prefix
      {R"({"type":"vector","fields":["a"],"storedValues":["b[*]"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       "cannot use [*] expansion for this type of index"},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    auto const res = ensureFails(c.definition);
    EXPECT_TRUE(IsError(res, TRI_ERROR_BAD_PARAMETER));
    EXPECT_EQ(res.errorMessage(), c.message);
  }
}

TEST_F(StorageEngineVectorIndexTest, FirstFailingCheckWins) {
  struct Case {
    VPackString definition;
    std::string message;
  };
  std::vector<Case> const cases{
      {R"({"type":"vector","fields":["a","b"],"params":1})"_vpack,
       "invalid number of index attributes"},
      {R"({"type":"vector","fields":["a"],"unique":true,)"
       R"("params":{"dimension":0,"metric":"l2"}})"_vpack,
       paramsError("Dimension must be greater than 0!")},
      {R"({"type":"vector","fields":["a"],"unique":true,)"
       R"("params":{"dimension":2,"metric":"l2","nLists":3,"factory":"Flat"}})"_vpack,
       "Vector index cannot be unique"},
      {R"({"type":"vector","fields":["a"],"storedValues":"b",)"
       R"("params":{"dimension":2,"metric":"l2","nLists":3,"factory":"Flat"}})"_vpack,
       "Invalid factory string 'Flat': expected an IVF index"},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    auto const res = ensureFails(c.definition);
    EXPECT_TRUE(IsError(res, TRI_ERROR_BAD_PARAMETER));
    EXPECT_EQ(res.errorMessage(), c.message);
  }
}

TEST_F(StorageEngineVectorIndexTest, UnparseableFactoryStringIsRejected) {
  auto const res = ensureFails(
      R"({"type":"vector","fields":["a"],"params":)"
      R"({"dimension":2,"metric":"l2","nLists":3,"factory":"IVF3,Random"}})"_vpack);

  // the rest is faiss' own text
  EXPECT_TRUE(IsError(res, TRI_ERROR_BAD_PARAMETER));
  EXPECT_THAT(std::string{res.errorMessage()},
              ::testing::StartsWith("Invalid factory string 'IVF3,Random': "));
}

TEST_F(StorageEngineVectorIndexTest, PlanEntryCreatesTheIndexUnderItsId) {
  // frozen Plan entry as EnsureIndex hands it over
  auto index = ensureCreated(
      R"({"collection":"s100","id":"4712","type":"vector","name":"vec",)"
      R"("estimates":false,"fields":["embedding"],"storedValues":["a","b.c"],)"
      R"("params":{"dimension":4,"metric":"cosine","nLists":3,)"
      R"("factory":"IVF3,Flat","trainingIterations":10,)"
      R"("defaultNProbe":2,"numberOfDocsPerCentroid":50},)"
      R"("sparse":true,"inBackground":true,"parallelism":3,)"
      R"("isBuilding":true,"coordinator":"CRDN-0001","coordinatorRebootId":1})"_vpack);
  ASSERT_NE(index, nullptr);

  EXPECT_TRUE(EqualsVPack(
      R"({"id":"4712","type":"vector","name":"vec","fields":["embedding"],)"
      R"("unique":false,"sparse":true,)"
      R"("params":{"dimension":4,"metric":"cosine","nLists":3,)"
      R"("factory":"IVF3,Flat","trainingIterations":10,)"
      R"("defaultNProbe":2,"numberOfDocsPerCentroid":50},)"
      R"("storedValues":["a","b.c"],"trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack,
      toVPack(*index, Index::Serialize::Basics).slice()));
}

TEST_F(StorageEngineVectorIndexTest, UnknownAttributesAreDroppedSilently) {
  auto index = ensureCreated(
      withAttribute(minimalVectorDefinition(), "foo", R"({"bar":1})"_vpack)
          .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_FALSE(
      toVPack(*index, Index::Serialize::Internals).slice().hasKey("foo"));
}

TEST_F(StorageEngineVectorIndexTest, SuppliedObjectIdIsIgnored) {
  auto index =
      ensureCreated(withAttribute(minimalVectorDefinition(),
                                  StaticStrings::ObjectId, R"("123")"_vpack)
                        .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_NE(std::static_pointer_cast<RocksDBIndex>(index)->objectId(), 123U);
}

TEST_F(StorageEngineVectorIndexTest, NumericIdIsKept) {
  auto index =
      ensureCreated(withAttribute(minimalVectorDefinition(),
                                  StaticStrings::IndexId, R"(4712)"_vpack)
                        .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->id().id(), 4712U);
}

TEST_F(StorageEngineVectorIndexTest, AnyParallelismIsAccepted) {
  // clamped to [1, 16], used only while building
  std::vector<VPackString> const values{R"(0)"_vpack, R"(100)"_vpack,
                                        R"("x")"_vpack};
  for (auto const& parallelism : values) {
    SCOPED_TRACE(parallelism.slice().toJson());
    VPackBuilder output;
    EXPECT_TRUE(
        IsOk(ensure(withAttribute(minimalVectorDefinition(),
                                  StaticStrings::IndexParallelism, parallelism)
                        .slice(),
                    output)));
  }
}

TEST_F(StorageEngineVectorIndexTest, StoredValuesAllowUpToThirtyTwo) {
  auto index = ensureCreated(withAttribute(minimalVectorDefinition(),
                                           StaticStrings::IndexStoredValues,
                                           storedValuesOf(32).slice())
                                 .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->storedValues().size(), 32U);

  auto const res = ensureFails(withAttribute(minimalVectorDefinition(),
                                             StaticStrings::IndexStoredValues,
                                             storedValuesOf(33).slice())
                                   .slice());
  EXPECT_TRUE(IsError(res, TRI_ERROR_BAD_PARAMETER));
  EXPECT_EQ(res.errorMessage(),
            "when parsing fields for stored values: invalid number of index "
            "attributes");
}

TEST_F(StorageEngineVectorIndexTest, StoredValuesMayRepeatTheIndexedField) {
  auto index = ensureCreated(withAttribute(minimalVectorDefinition(),
                                           StaticStrings::IndexStoredValues,
                                           R"(["embedding"])"_vpack)
                                 .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(storedValuePaths(*index), std::vector<std::string>{"embedding"});
}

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
  // insert writes from this list
  EXPECT_EQ(storedValuePaths(*reloaded), expectedPaths);
  EXPECT_TRUE(
      EqualsVPack(expected, toVPack(*reloaded, Index::Serialize::Internals)
                                .slice()
                                .get(StaticStrings::IndexStoredValues)));
}

TEST_F(StorageEngineVectorIndexTest, ErrorMessageOnlyWhileUnusable) {
  auto untrained = ensureCreated(minimalVectorDefinition());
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
  // a numeric id never matches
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
