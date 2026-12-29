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
#include "Basics/StaticStrings.h"
#include "Basics/VelocyPackAssertions.h"
#include "Basics/voc-errors.h"
#include "Indexes/Index.h"
#include "Indexes/Properties/IndexDescriptor.h"
#include "Indexes/VectorIndexDefinition.h"
#include "Inspection/VPack.h"
#include "VectorIndex/Definition.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"
#include "VocBase/Properties/InspectContexts.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Builder.h>
#include <velocypack/Exception.h>
#include <velocypack/Parser.h>
#include <velocypack/Slice.h>
#include <velocypack/String.h>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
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

constexpr std::string_view kParams = R"({"dimension":2,"metric":"l2"})";

velocypack::Builder definitionWith(std::string_view fields,
                                   std::string_view storedValues,
                                   std::string_view params = kParams) {
  return *velocypack::Parser::fromJson(absl::StrCat(
      R"({"type":"vector","fields":)", fields, R"(,"storedValues":)",
      storedValues, R"(,"params":)", params, "}"));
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

TEST(VectorIndexDescriptorTest, StoredShapeRoundTrips) {
  for (
      auto const& definition :
      {R"({"id":"4711","type":"vector","name":"vec","fields":["embedding"],)"
       R"("objectId":"9000000000000000001","sparse":true,)"
       R"("params":{"dimension":2,"metric":"l2","nLists":1},)"
       R"("storedValues":["a","b.c"],"trainedData":{"codeData":[1,2,3]}})"_vpack,
       R"({"id":"4711","type":"vector","name":"vec","fields":["embedding"],)"
       R"("objectId":"9000000000000000001",)"
       R"("params":{"dimension":2,"metric":"l2"}})"_vpack}) {
    SCOPED_TRACE(definition.toJson());
    auto first = parsed(definition.slice());
    auto const saved =
        velocypack::serializeWithContext(first, InspectInternalContext{});
    EXPECT_EQ(saved.slice().hasKey("trainedData"),
              definition.slice().hasKey("trainedData"));

    auto const second = parsed(saved.slice());
    EXPECT_TRUE(second.common == first.common);
    EXPECT_TRUE(second.params == first.params);
    EXPECT_EQ(second.storedValues, first.storedValues);
    ASSERT_EQ(second.trainedData.isEmpty(), first.trainedData.isEmpty());
    if (!first.trainedData.isEmpty()) {
      EXPECT_TRUE(
          EqualsVPack(first.trainedData.slice(), second.trainedData.slice()));
    }
  }
}

TEST(VectorIndexDescriptorTest, UserShapeLeavesServerFieldsOut) {
  auto first = parsed(
      R"({"id":"4711","type":"vector","name":"vec","fields":["embedding"],)"
      R"("objectId":"9000000000000000001",)"
      R"("params":{"dimension":2,"metric":"l2"},)"
      R"("storedValues":["a"],"trainedData":{"codeData":[1,2,3]}})"_vpack
          .slice());
  auto const saved = velocypack::serialize(first);
  EXPECT_FALSE(saved.slice().hasKey(StaticStrings::ObjectId));
  EXPECT_FALSE(saved.slice().hasKey("trainedData"));

  auto const second = parsed(saved.slice());
  EXPECT_EQ(second.common.id, first.common.id);
  EXPECT_EQ(second.common.name, first.common.name);
  EXPECT_EQ(second.common.fields, first.common.fields);
  EXPECT_EQ(second.common.objectId, 0u);
  EXPECT_TRUE(second.params == first.params);
  EXPECT_EQ(second.storedValues, first.storedValues);
  EXPECT_TRUE(second.trainedData.isEmpty());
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

  auto const numericId =
      parsed(R"({"id":4711,"type":"vector","fields":["embedding"],)"
             R"("params":{"dimension":2,"metric":"l2"}})"_vpack.slice())
          .common.name;
  EXPECT_THAT(numericId, testing::StartsWith("idx_"));
  EXPECT_NE(numericId, "idx_4711");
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

TEST(VectorIndexDescriptorTest, AnyBracketIsRejectedAsExpansion) {
  for (std::string_view path :
       {"embedding[*]", "embedding[0]", "embedding[*][*]", "embedding[*"}) {
    auto const quoted = absl::StrCat(R"([")", path, R"("])");
    for (auto const& definition :
         {definitionWith(quoted, "[]"),
          definitionWith(R"(["embedding"])", quoted)}) {
      SCOPED_TRACE(definition.toJson());
      auto const res = parse(definition.slice());
      EXPECT_EQ(res.errorNumber(), TRI_ERROR_BAD_PARAMETER);
      EXPECT_EQ(res.errorMessage(),
                "cannot use [*] expansion for this type of index");
    }
  }
}

TEST(VectorIndexDescriptorTest, NonStringPathIsRejected) {
  for (auto const& definition : {definitionWith("[1]", "[]"),
                                 definitionWith(R"(["embedding"])", "[1]")}) {
    SCOPED_TRACE(definition.toJson());
    auto const res = parse(definition.slice());
    EXPECT_EQ(res.errorNumber(), TRI_ERROR_ARANGO_ATTRIBUTE_PARSER_FAILED);
    EXPECT_EQ(res.errorMessage(), "invalid index description");
  }
}

TEST(VectorIndexDescriptorTest, ErrorsFollowTheLoadOrder) {
  constexpr std::string_view badParams = R"({"dimension":0,"metric":"l2"})";
  EXPECT_EQ(
      parse(R"({"type":"vector","fields":["a[*]"],"objectId":-1,)"
            R"("storedValues":[1],"params":{"dimension":0}})"_vpack.slice())
          .errorNumber(),
      TRI_ERROR_BAD_PARAMETER);
  // parse only turns a basics::Exception into a Result
  EXPECT_THROW(
      std::ignore = parse(R"({"type":"vector","fields":["embedding"],)"
                          R"("objectId":-1,"storedValues":[1],)"
                          R"("params":{"dimension":0}})"_vpack.slice()),
      velocypack::Exception);
  EXPECT_EQ(parse(definitionWith(R"(["embedding"])", "[1]", badParams).slice())
                .errorNumber(),
            TRI_ERROR_ARANGO_ATTRIBUTE_PARSER_FAILED);
  EXPECT_EQ(parse(definitionWith(R"(["embedding"])", "[]", badParams).slice())
                .errorNumber(),
            TRI_ERROR_DESERIALIZE);
}

TEST(VectorIndexDescriptorTest, NameIsTheStoredType) {
  EXPECT_EQ(VectorIndexDescriptor::name,
            Index::oldtypeName(VectorIndexDescriptor::type));
}

TEST(VectorIndexDescriptorTest, ChecksNoMoreThanTheConstructor) {
  // rejected by normalize on create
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
