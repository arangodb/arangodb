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
///
////////////////////////////////////////////////////////////////////////////////

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "Basics/AttributeNameParser.h"
#include "Basics/VelocyPackAssertions.h"
#include "Basics/voc-errors.h"
#include "Indexes/Properties/IndexDescriptor.h"
#include "Indexes/VectorIndexDefinition.h"
#include "VectorIndex/Definition.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"

#include <velocypack/Slice.h>
#include <velocypack/String.h>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace arangodb::tests {

using velocypack::operator""_vpack;

namespace {

ResultT<IndexDescriptor> parse(velocypack::Slice definition) {
  return VectorIndexDefinition{}.parse(definition);
}

VectorIndexDescriptor parsed(velocypack::Slice definition) {
  auto res = parse(definition);
  if (res.fail()) {
    ADD_FAILURE() << res.errorMessage();
    return {};
  }
  EXPECT_EQ(res->type(), IndexType::Vector);
  return std::get<VectorIndexDescriptor>(std::move(*res));
}

std::vector<std::vector<basics::AttributeName>> paths(
    std::initializer_list<std::string_view> names) {
  std::vector<std::vector<basics::AttributeName>> result;
  for (auto name : names) {
    basics::TRI_ParseAttributeString(name, result.emplace_back(),
                                     /*allowExpansion*/ false);
  }
  return result;
}

}  // namespace

TEST(VectorIndexDescriptorTest, MarkerParsesIntoEverythingItStores) {
  auto const d = parsed(
      R"({"id":"4711","type":"vector","name":"vec","fields":["embedding"],)"
      R"("objectId":"9000000000000000001","unique":false,"sparse":true,)"
      R"("params":{"dimension":2,"metric":"l2","nLists":1,)"
      R"("trainingIterations":25,"defaultNProbe":1},)"
      R"("storedValues":["a","b.c"],"trainedData":{"codeData":[1,2,3]},)"
      R"("trainingState":"unusable",)"
      R"("errorMessage":"not enough training data for vector index"})"_vpack
          .slice());

  EXPECT_TRUE(d.common ==
              (IndexCommonProperties{.id = IndexId{4711},
                                     .name = "vec",
                                     .objectId = 9000000000000000001ULL,
                                     .fields = paths({"embedding"}),
                                     .unique = false,
                                     .sparse = true}));
  EXPECT_TRUE(d.params ==
              (vector::UserDefinition{.dimension = 2,
                                      .metric = vector::SimilarityMetric::kL2,
                                      .nLists = std::size_t{1},
                                      .trainingIterations = 25,
                                      .defaultNProbe = 1,
                                      .numberOfDocsPerCentroid = 100,
                                      .factory = std::nullopt}));
  EXPECT_EQ(d.storedValues, paths({"a", "b.c"}));
  EXPECT_TRUE(EqualsVPack(R"({"codeData":[1,2,3]})"_vpack.slice(),
                          d.trainedData.slice()));
}

TEST(VectorIndexDescriptorTest, IdIsReadFromAStringOrANumber) {
  for (auto const& definition :
       {R"({"id":"4711","type":"vector","fields":["embedding"],)"
        R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
        R"({"id":4711,"type":"vector","fields":["embedding"],)"
        R"("params":{"dimension":2,"metric":"l2"}})"_vpack}) {
    EXPECT_EQ(parsed(definition.slice()).common.id, IndexId{4711});
  }
}

TEST(VectorIndexDescriptorTest, MissingKeysGetTheConstructorDefaults) {
  auto const d =
      parsed(R"({"id":"4711","type":"vector","fields":["embedding"],)"
             R"("params":{"dimension":2,"metric":"l2"}})"_vpack.slice());
  EXPECT_EQ(d.common.name, "idx_4711");
  EXPECT_EQ(d.common.objectId, 0u);
  EXPECT_FALSE(d.common.unique);
  EXPECT_FALSE(d.common.sparse);
  EXPECT_TRUE(d.storedValues.empty());
  EXPECT_TRUE(d.trainedData.isEmpty());
  EXPECT_TRUE(vector::isNListsScaling(d.params.nLists));

  EXPECT_THAT(parsed(R"({"type":"vector","fields":["embedding"],)"
                     R"("params":{"dimension":2,"metric":"l2"}})"_vpack.slice())
                  .common.name,
              testing::StartsWith("idx_"));
}

TEST(VectorIndexDescriptorTest, WrongTypesFallBackToTheDefaults) {
  auto const d =
      parsed(R"({"id":"4711","type":"vector","name":1,"fields":"embedding",)"
             R"("unique":"yes","sparse":null,"storedValues":null,)"
             R"("params":{"dimension":2,"metric":"l2"}})"_vpack.slice());
  EXPECT_EQ(d.common.name, "idx_4711");
  EXPECT_TRUE(d.common.fields.empty());
  EXPECT_FALSE(d.common.unique);
  EXPECT_FALSE(d.common.sparse);
  EXPECT_TRUE(d.storedValues.empty());
}

TEST(VectorIndexDescriptorTest, UnknownKeysAreDroppedExceptInsideParams) {
  auto const d =
      parsed(R"({"type":"vector","name":"vec","fields":["embedding"],)"
             R"("estimates":true,"inBackground":true,"parallelism":3,)"
             R"("storedValues":["a","b.c"],"foo":{"bar":1},)"
             R"("params":{"dimension":4,"metric":"cosine","nLists":3}})"_vpack
                 .slice());
  EXPECT_EQ(d.common.name, "vec");
  EXPECT_EQ(d.storedValues, paths({"a", "b.c"}));

  auto const res = parse(
      R"({"type":"vector","fields":["embedding"],)"
      R"("params":{"dimension":2,"metric":"l2","nProbe":1}})"_vpack.slice());
  EXPECT_EQ(res.errorNumber(), TRI_ERROR_DESERIALIZE);
  EXPECT_THAT(std::string{res.errorMessage()},
              testing::HasSubstr("Found unexpected attribute 'nProbe'"));
}

TEST(VectorIndexDescriptorTest, ExpansionIsRejected) {
  for (auto const& definition :
       {R"({"type":"vector","fields":["embedding[*]"],)"
        R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
        R"({"type":"vector","fields":["embedding"],"storedValues":["a[*]"],)"
        R"("params":{"dimension":2,"metric":"l2"}})"_vpack}) {
    auto const res = parse(definition.slice());
    EXPECT_EQ(res.errorNumber(), TRI_ERROR_BAD_PARAMETER);
    EXPECT_EQ(res.errorMessage(),
              "cannot use [*] expansion for this type of index");
  }
}

TEST(VectorIndexDescriptorTest, ChecksNoMoreThanTheConstructor) {
  // each one is rejected by normalize() on create
  for (
      auto const& definition :
      {R"({"type":"vector","fields":["embedding"],"unique":true,)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       R"({"type":"vector","fields":[],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       R"({"type":"vector","fields":["a","b"],)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack,
       R"({"type":"vector","fields":["embedding"],)"
       R"("params":{"dimension":2,"metric":"l2","factory":"IVF4,Flat"}})"_vpack}) {
    EXPECT_TRUE(parse(definition.slice()).ok()) << definition.slice().toJson();
  }
}

}  // namespace arangodb::tests
