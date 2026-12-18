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

#include "RocksDBEngine/StorageEngineIndexDefinitionTest.h"

#include "Basics/Exceptions.h"
#include "Basics/ResultAssertions.h"
#include "Basics/StaticStrings.h"
#include "Basics/VelocyPackAssertions.h"
#include "Basics/VelocyPackHelper.h"
#include "Basics/voc-errors.h"
#include "RocksDBEngine/RocksDBColumnFamilyManager.h"
#include "RocksDBEngine/RocksDBGeoIndex.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/vocbase.h"

#include <s2/s2cell_id.h>
#include <s2/s2latlng.h>
#include <velocypack/Builder.h>
#include <velocypack/Collection.h>
#include <velocypack/String.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace arangodb::tests {

using velocypack::operator""_vpack;

namespace {

VPackString geoDefinition() {
  return R"({"type": "geo", "fields": ["location"]})"_vpack;
}

VPackString geo1Definition() {
  return R"({"type": "geo1", "fields": ["location"]})"_vpack;
}

VPackString geo2Definition() {
  return R"({"type": "geo2", "fields": ["lat", "lon"]})"_vpack;
}

VPackString fullGeoDefinition() {
  return R"({
    "type": "geo",
    "name": "loc",
    "fields": ["location"],
    "geoJson": true,
    "legacyPolygons": false,
    "maxNumCoverCells": 12,
    "worstIndexedLevel": 5,
    "bestIndexedLevel": 20,
    "inBackground": false
  })"_vpack;
}

VPackString storedDefinition() {
  return R"({
    "id": "4720",
    "type": "geo",
    "fields": ["location"]
  })"_vpack;
}

VPackString defaults() {
  // engine defaults, ensureIndex passes legacyPolygons false
  return R"({
    "unique": false,
    "sparse": true,
    "maxNumCoverCells": 8,
    "worstIndexedLevel": 4,
    "bestIndexedLevel": 17,
    "geoJson": false,
    "legacyPolygons": true
  })"_vpack;
}

VPackBuilder withDefaults(VPackSlice definition) {
  return VPackCollection::merge(defaults(), definition, /*mergeValues*/ false);
}

VPackString polygonDocument() {
  return R"({
    "location": {
      "type": "Polygon",
      "coordinates": [[[20, 10], [21, 10], [21, 11], [20, 11], [20, 10]]]
    }
  })"_vpack;
}

VPackBuilder storedWith(std::string_view key, VPackSlice value) {
  return withKey(storedDefinition(), key, value);
}

RocksDBGeoIndex const& asGeo(Index const& index) {
  return dynamic_cast<RocksDBGeoIndex const&>(index);
}

bool usesGeoColumnFamily(Index const& index) {
  return asGeo(index).columnFamily() ==
         RocksDBColumnFamilyManager::get(
             RocksDBColumnFamilyManager::Family::GeoIndex);
}

std::vector<S2CellId> polygonCells(Index const& index, S2Point& centroid) {
  std::vector<S2CellId> cells;
  EXPECT_TRUE(
      IsOk(asGeo(index).indexCells(polygonDocument(), cells, centroid)));
  return cells;
}

}  // namespace

class StorageEngineGeoIndexTest : public StorageEngineIndexDefinitionTest {
 protected:
  // on one collection a second create would return the first index
  std::shared_ptr<Index> makeFreshIndex(VPackSlice definition) {
    bool created = false;
    auto index =
        freshCollection().createIndex(definition, created).waitAndGet();
    EXPECT_TRUE(created);
    return index;
  }
};

TEST_F(StorageEngineGeoIndexTest, EveryTypeSerializesWithDefaults) {
  struct Case {
    VPackString definition;
    IndexType type;
    bool pointsOnly;
  };
  std::vector<Case> const cases{
      {geoDefinition(), IndexType::Geo, false},
      {geo1Definition(), IndexType::Geo1, true},
      {geo2Definition(), IndexType::Geo2, true},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    auto index = makeIndex(c.definition);
    ASSERT_NE(index, nullptr);
    EXPECT_EQ(index->type(), c.type);
    EXPECT_EQ(asGeo(*index).pointsOnly(), c.pointsOnly);
    EXPECT_TRUE(usesGeoColumnFamily(*index));

    auto out = toVPack(*index, Index::Serialize::Basics);
    EXPECT_EQ(basics::VelocyPackHelper::getStringView(
                  out.slice(), StaticStrings::IndexId, ""),
              std::to_string(index->id().id()));
    EXPECT_TRUE(basics::VelocyPackHelper::getStringView(
                    out.slice(), StaticStrings::IndexName, "")
                    .starts_with("idx_"));
    EXPECT_TRUE(EqualsVPack(withDefaults(c.definition).slice(),
                            withoutKeys(out.slice(), {StaticStrings::IndexId,
                                                      StaticStrings::IndexName})
                                .slice()));
  }
}

TEST_F(StorageEngineGeoIndexTest, FullDefinitionSerializesPersistedOptions) {
  auto index = makeIndex(fullGeoDefinition());
  ASSERT_NE(index, nullptr);

  // inBackground isn't persisted
  auto out = toVPack(*index, Index::Serialize::Basics);
  EXPECT_TRUE(EqualsVPack(
      R"({
        "type": "geo",
        "name": "loc",
        "fields": ["location"],
        "unique": false,
        "sparse": true,
        "maxNumCoverCells": 12,
        "worstIndexedLevel": 5,
        "bestIndexedLevel": 20,
        "geoJson": true,
        "legacyPolygons": false
      })"_vpack,
      withoutKeys(out.slice(), {StaticStrings::IndexId}).slice()));
}

TEST_F(StorageEngineGeoIndexTest, GeoJsonIsIgnoredForTwoFields) {
  auto index = makeIndex(R"({
    "type": "geo",
    "fields": ["lat", "lon"],
    "geoJson": true
  })"_vpack);
  ASSERT_NE(index, nullptr);
  EXPECT_TRUE(EqualsVPack(
      R"(false)"_vpack,
      toVPack(*index, Index::Serialize::Basics).slice().get("geoJson")));
}

TEST_F(StorageEngineGeoIndexTest, FieldsAndGeoJsonDecideCoordinateOrder) {
  struct Case {
    VPackString definition;
    VPackString document;
  };
  // latitude 10, longitude 20
  std::vector<Case> const cases{
      {R"({"type": "geo", "fields": ["pos.loc"]})"_vpack,
       R"({"pos": {"loc": [10, 20]}})"_vpack},
      {R"({
        "type": "geo",
        "fields": ["pos.loc"],
        "geoJson": true
      })"_vpack,
       R"({"pos": {"loc": [20, 10]}})"_vpack},
      {R"({"type": "geo", "fields": ["pos.lat", "pos.lon"]})"_vpack,
       R"({"pos": {"lat": 10, "lon": 20}})"_vpack},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    auto index = makeIndex(c.definition);
    ASSERT_NE(index, nullptr);

    std::vector<S2CellId> cells;
    S2Point centroid;
    ASSERT_TRUE(IsOk(asGeo(*index).indexCells(c.document, cells, centroid)));
    S2LatLng const point(centroid);
    EXPECT_NEAR(point.lat().degrees(), 10.0, 1e-9);
    EXPECT_NEAR(point.lng().degrees(), 20.0, 1e-9);
  }
}

TEST_F(StorageEngineGeoIndexTest, LegacyPolygonsDecidesIfCentroidIsIndexed) {
  auto legacy = makeFreshIndex(R"({
    "type": "geo",
    "fields": ["location"],
    "geoJson": true,
    "legacyPolygons": true
  })"_vpack);
  ASSERT_NE(legacy, nullptr);
  S2Point centroid;
  auto cells = polygonCells(*legacy, centroid);
  ASSERT_FALSE(cells.empty());
  EXPECT_TRUE(std::none_of(cells.begin(), cells.end(),
                           [](S2CellId cell) { return cell.is_leaf(); }));

  auto current = makeFreshIndex(R"({
    "type": "geo",
    "fields": ["location"],
    "geoJson": true,
    "legacyPolygons": false
  })"_vpack);
  ASSERT_NE(current, nullptr);
  cells = polygonCells(*current, centroid);
  ASSERT_FALSE(cells.empty());
  EXPECT_EQ(cells.back(), S2CellId(centroid));
}

TEST_F(StorageEngineGeoIndexTest, CoverLevelsBoundIndexedCells) {
  struct Case {
    VPackString definition;
    int worst;
    int best;
  };
  std::vector<Case> const cases{
      {R"({
        "type": "geo",
        "fields": ["location"],
        "geoJson": true,
        "legacyPolygons": true
      })"_vpack,
       4, 17},
      {R"({
        "type": "geo",
        "fields": ["location"],
        "geoJson": true,
        "legacyPolygons": true,
        "worstIndexedLevel": 10,
        "bestIndexedLevel": 10
      })"_vpack,
       10, 10},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    auto index = makeFreshIndex(c.definition);
    ASSERT_NE(index, nullptr);
    S2Point centroid;
    auto const cells = polygonCells(*index, centroid);
    ASSERT_FALSE(cells.empty());
    for (auto const cell : cells) {
      EXPECT_GE(cell.level(), c.worst);
      EXPECT_LE(cell.level(), c.best);
    }
  }
}

TEST_F(StorageEngineGeoIndexTest, InternalsMarkerRoundTripsThroughReload) {
  for (auto const& definition : {geoDefinition(), geo1Definition(),
                                 geo2Definition(), fullGeoDefinition()}) {
    SCOPED_TRACE(definition.slice().toJson());
    auto index = makeIndex(definition);
    ASSERT_NE(index, nullptr);

    auto marker = toVPack(*index, Index::Serialize::Internals);
    EXPECT_EQ(basics::VelocyPackHelper::getStringView(
                  marker.slice(), StaticStrings::ObjectId, ""),
              std::to_string(asGeo(*index).objectId()));
    EXPECT_TRUE(EqualsVPack(
        toVPack(*index, Index::Serialize::Basics).slice(),
        withoutKeys(marker.slice(), {StaticStrings::ObjectId}).slice()));

    auto reloaded = loadIndex(marker.slice());
    ASSERT_NE(reloaded, nullptr);
    EXPECT_EQ(reloaded->type(), index->type());
    EXPECT_TRUE(usesGeoColumnFamily(*reloaded));
    EXPECT_TRUE(
        EqualsVPack(marker.slice(),
                    toVPack(*reloaded, Index::Serialize::Internals).slice()));
  }
}

TEST_F(StorageEngineGeoIndexTest, OldMarkerReloadsWithLegacyPolygons) {
  // as 3.9 wrote it, fix the reader rather than this literal
  auto const marker = R"({
    "id": "4711",
    "type": "geo",
    "name": "loc",
    "fields": ["location"],
    "objectId": "9000000000000000001",
    "unique": false,
    "sparse": true,
    "maxNumCoverCells": 8,
    "worstIndexedLevel": 4,
    "bestIndexedLevel": 17,
    "geoJson": true
  })"_vpack;
  auto index = loadIndex(marker);
  ASSERT_NE(index, nullptr);
  EXPECT_TRUE(EqualsVPack(
      withKey(marker, StaticStrings::IndexLegacyPolygons, VPackValue(true))
          .slice(),
      toVPack(*index, Index::Serialize::Internals).slice()));
}

TEST_F(StorageEngineGeoIndexTest, MissingKeysGetDefaultsOnStartupAndRestore) {
  auto const expected =
      withKey(withDefaults(storedDefinition()).slice(),
              StaticStrings::IndexName, VPackValue("idx_4720"));

  auto loaded = loadIndex(storedDefinition());
  ASSERT_NE(loaded, nullptr);
  EXPECT_TRUE(EqualsVPack(
      expected.slice(), toVPack(*loaded, Index::Serialize::Inventory).slice()));

  auto restored = restore(storedDefinition());
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(
      EqualsVPack(expected.slice(),
                  toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineGeoIndexTest, MatchesDefinitionComparesFieldsAndGeoJson) {
  auto oneField = makeIndex(R"({
    "type": "geo",
    "fields": ["location"],
    "geoJson": true
  })"_vpack);
  ASSERT_NE(oneField, nullptr);
  auto twoFields =
      makeIndex(R"({"type": "geo", "fields": ["lat", "lon"]})"_vpack);
  ASSERT_NE(twoFields, nullptr);

  struct Case {
    std::shared_ptr<Index> index;
    VPackString definition;
    bool matches;
  };
  std::vector<Case> const cases{
      {oneField,
       R"({
         "type": "geo",
         "fields": ["location"],
         "geoJson": true
       })"_vpack,
       true},
      {oneField,
       R"({
         "type": "geo",
         "name": "other",
         "fields": ["location"],
         "unique": false,
         "sparse": true,
         "geoJson": true
       })"_vpack,
       true},
      // current behavior, these aren't compared
      {oneField,
       R"({
         "type": "geo",
         "fields": ["location"],
         "geoJson": true,
         "legacyPolygons": false,
         "maxNumCoverCells": 12,
         "worstIndexedLevel": 5,
         "bestIndexedLevel": 20
       })"_vpack,
       true},
      {oneField, R"({"type": "geo", "fields": ["location"]})"_vpack, false},
      {oneField,
       R"({
         "type": "geo",
         "fields": ["other"],
         "geoJson": true
       })"_vpack,
       false},
      {oneField,
       R"({
         "type": "geo",
         "fields": ["location", "other"],
         "geoJson": true
       })"_vpack,
       false},
      {oneField,
       R"({
         "type": "geo",
         "fields": ["location"],
         "sparse": false,
         "geoJson": true
       })"_vpack,
       false},
      {oneField,
       R"({
         "type": "geo",
         "fields": ["location"],
         "unique": true,
         "geoJson": true
       })"_vpack,
       false},
      {twoFields, R"({"type": "geo", "fields": ["lat", "lon"]})"_vpack, true},
      // geoJson only counts for one field
      {twoFields,
       R"({
         "type": "geo",
         "fields": ["lat", "lon"],
         "geoJson": true
       })"_vpack,
       true},
      {twoFields, R"({"type": "geo", "fields": ["lon", "lat"]})"_vpack, false},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.definition.slice().toJson());
    EXPECT_EQ(c.index->matchesDefinition(c.definition), c.matches);
  }
}

TEST_F(StorageEngineGeoIndexTest, MatchesDefinitionOnlyComparesIdIfGiven) {
  auto index = makeIndex(geoDefinition());
  ASSERT_NE(index, nullptr);
  auto const id = std::to_string(index->id().id());
  auto const otherId = std::to_string(index->id().id() + 1);
  auto const different = R"({
    "type": "geo",
    "fields": ["other"],
    "unique": true,
    "sparse": false,
    "geoJson": true
  })"_vpack;

  EXPECT_TRUE(index->matchesDefinition(
      withKey(different, StaticStrings::IndexId, VPackValue(id)).slice()));
  EXPECT_FALSE(index->matchesDefinition(
      withKey(geoDefinition(), StaticStrings::IndexId, VPackValue(otherId))
          .slice()));
  // a numeric id never matches
  EXPECT_FALSE(
      index->matchesDefinition(withKey(geoDefinition(), StaticStrings::IndexId,
                                       VPackValue(index->id().id()))
                                   .slice()));
}

TEST_F(StorageEngineGeoIndexTest,
       CreatingMatchingDefinitionReturnsExistingIndex) {
  auto index = makeIndex(geoDefinition());
  ASSERT_NE(index, nullptr);

  auto const otherPolygons = R"({
    "type": "geo",
    "name": "other",
    "fields": ["location"],
    "legacyPolygons": false
  })"_vpack;
  auto const otherFields = R"({"type": "geo", "fields": ["other"]})"_vpack;
  // current behavior, legacyPolygons isn't compared
  std::vector<VPackBuilder> const matching{
      VPackBuilder(otherPolygons),
      withKey(otherFields, StaticStrings::IndexId,
              VPackValue(std::to_string(index->id().id())))};

  for (auto const& definition : matching) {
    SCOPED_TRACE(definition.toJson());
    bool created = true;
    auto existing =
        _collection->createIndex(definition.slice(), created).waitAndGet();
    EXPECT_FALSE(created);
    ASSERT_NE(existing, nullptr);
    EXPECT_EQ(existing->id(), index->id());
    EXPECT_TRUE(EqualsVPack(R"(true)"_vpack,
                            toVPack(*existing, Index::Serialize::Basics)
                                .slice()
                                .get("legacyPolygons")));
  }
}

TEST_F(StorageEngineGeoIndexTest, ConflictingNameOrIdIsRejected) {
  auto index = makeIndex(R"({
    "type": "geo",
    "name": "loc",
    "fields": ["location"]
  })"_vpack);
  ASSERT_NE(index, nullptr);

  auto const sameName = R"({
    "type": "geo",
    "name": "loc",
    "fields": ["other"]
  })"_vpack;
  // an id only matches an index of the same type
  std::vector<VPackBuilder> const conflicting{
      VPackBuilder(sameName),
      withKey(geo1Definition(), StaticStrings::IndexId,
              VPackValue(std::to_string(index->id().id())))};

  for (auto const& definition : conflicting) {
    SCOPED_TRACE(definition.toJson());
    auto const res = basics::catchVoidToResult([&] {
      bool created = false;
      std::ignore =
          _collection->createIndex(definition.slice(), created).waitAndGet();
    });
    EXPECT_TRUE(IsError(res, TRI_ERROR_ARANGO_DUPLICATE_IDENTIFIER));
    EXPECT_EQ(res.errorMessage(), "duplicate value for `id` or `name`");
  }
}

TEST_F(StorageEngineGeoIndexTest, CatalogEqualComparesPlanWithLocalIndex) {
  auto index = makeIndex(R"({
    "type": "geo",
    "fields": ["location"],
    "geoJson": true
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
        "type": "geo",
        "fields": ["location"],
        "geoJson": true
      })"_vpack,
       true},
      // geoJson is only compared if the plan has it
      {R"({"type": "geo", "fields": ["location"]})"_vpack, true},
      {R"({
        "type": "geo",
        "fields": ["location"],
        "geoJson": false
      })"_vpack,
       false},
      // unlike matchesDefinition, sparse isn't compared
      {R"({
        "type": "geo",
        "fields": ["location"],
        "sparse": false
      })"_vpack,
       true},
      // current behavior, neither is compared
      {R"({
        "type": "geo",
        "fields": ["location"],
        "legacyPolygons": false,
        "maxNumCoverCells": 12
      })"_vpack,
       true},
      {R"({
        "type": "geo",
        "fields": ["location"],
        "unique": true
      })"_vpack,
       false},
      {R"({"type": "geo", "fields": ["other"]})"_vpack, false},
      {R"({"type": "geo1", "fields": ["location"]})"_vpack, false},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.plan.slice().toJson());
    EXPECT_EQ(Index::compare(engine().indexTypeCatalog(), c.plan.slice(),
                             local.slice(), _database->name()),
              c.equal);
  }
}

TEST_F(StorageEngineGeoIndexTest, CreateKeepsAGivenId) {
  // DB servers create shard indexes under their Plan id
  auto index = makeIndex(
      withKey(geoDefinition(), StaticStrings::IndexId, VPackValue("4712"))
          .slice());
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->id(), IndexId{4712});
}

TEST_F(StorageEngineGeoIndexTest, FrozenDumpRestores) {
  auto const dump = R"({
    "id": "4714",
    "type": "geo",
    "name": "loc",
    "fields": ["location"],
    "unique": false,
    "sparse": true,
    "maxNumCoverCells": 8,
    "worstIndexedLevel": 4,
    "bestIndexedLevel": 17,
    "geoJson": true,
    "legacyPolygons": false
  })"_vpack;

  auto restored = restore(dump);
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(usesGeoColumnFamily(*restored));
  EXPECT_TRUE(EqualsVPack(
      dump, toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineGeoIndexTest, StartupRestoreAndCreateReadTheSameValues) {
  struct Case {
    std::string_view key;
    VPackString stored;
    VPackString loaded;
  };
  std::vector<Case> const cases{
      // forced by the geo index
      {StaticStrings::IndexUnique, R"(true)"_vpack, R"(false)"_vpack},
      {StaticStrings::IndexSparse, R"(false)"_vpack, R"(true)"_vpack},
      {"geoJson", R"(true)"_vpack, R"(true)"_vpack},
      {StaticStrings::IndexLegacyPolygons, R"(false)"_vpack, R"(false)"_vpack},
      // out of range, but nothing validates them
      {"maxNumCoverCells", R"(0)"_vpack, R"(0)"_vpack},
      {"worstIndexedLevel", R"(31)"_vpack, R"(31)"_vpack},
      {"bestIndexedLevel", R"(31)"_vpack, R"(31)"_vpack},
  };

  for (auto const& c : cases) {
    auto const stored = storedWith(c.key, c.stored);
    SCOPED_TRACE(stored.toJson());

    auto const expectLoaded = [&](std::string_view path,
                                  std::shared_ptr<Index> const& index) {
      SCOPED_TRACE(path);
      ASSERT_NE(index, nullptr);
      EXPECT_TRUE(EqualsVPack(
          c.loaded,
          toVPack(*index, Index::Serialize::Internals).slice().get(c.key)));
    };

    expectLoaded("startup", loadIndex(stored.slice()));
    EXPECT_NO_THROW(expectLoaded("restore", restore(stored.slice())));
    bool created = false;
    EXPECT_NO_THROW(expectLoaded(
        "create",
        freshCollection().createIndex(stored.slice(), created).waitAndGet()));
    EXPECT_TRUE(created);
  }
}

TEST_F(StorageEngineGeoIndexTest, OldDumpLoadsWithoutObsoleteAttributes) {
  // as 3.3 dumped it, fix the reader rather than this literal
  auto const dump = R"({
    "id": "4720",
    "type": "geo1",
    "fields": ["location"],
    "geoJson": false,
    "constraint": false,
    "unique": false,
    "ignoreNull": true,
    "sparse": true
  })"_vpack;
  auto const expected = withKey(
      withDefaults(withoutKeys(dump, {"constraint", "ignoreNull"}).slice())
          .slice(),
      StaticStrings::IndexName, VPackValue("idx_4720"));

  auto loaded = loadIndex(dump);
  ASSERT_NE(loaded, nullptr);
  EXPECT_TRUE(EqualsVPack(
      expected.slice(), toVPack(*loaded, Index::Serialize::Inventory).slice()));

  auto restored = restore(dump);
  ASSERT_NE(restored, nullptr);
  EXPECT_TRUE(
      EqualsVPack(expected.slice(),
                  toVPack(*restored, Index::Serialize::Inventory).slice()));
}

TEST_F(StorageEngineGeoIndexTest, InvalidFieldsAreSkippedAtStartupButRestored) {
  ASSERT_NE(loadIndex(storedDefinition()), nullptr);
  ASSERT_NE(restore(storedDefinition()), nullptr);

  // current behavior, startup validates the fields and restore doesn't
  for (auto const& fields : {R"(["_id"])"_vpack, R"(["a", "a"])"_vpack}) {
    auto const stored = storedWith(StaticStrings::IndexFields, fields);
    SCOPED_TRACE(stored.toJson());
    EXPECT_EQ(loadIndex(stored.slice()), nullptr);

    auto restored = restore(stored.slice());
    ASSERT_NE(restored, nullptr);
    EXPECT_TRUE(
        EqualsVPack(fields, toVPack(*restored, Index::Serialize::Inventory)
                                .slice()
                                .get(StaticStrings::IndexFields)));
  }
}

TEST_F(StorageEngineGeoIndexTest, StartupSkipsRestoreAndCreateRejectInvalid) {
  ASSERT_NE(loadIndex(storedDefinition()), nullptr);
  ASSERT_NE(restore(storedDefinition()), nullptr);

  constexpr std::string_view wrongFieldCount =
      "geo index can only be created with one or two fields.";
  struct Case {
    VPackBuilder stored;
    std::string_view message;
  };
  std::vector<Case> const cases{
      {withoutKeys(storedDefinition(), {StaticStrings::IndexId}),
       "cannot restore index without index identifier"},
      {storedWith(StaticStrings::IndexFields, R"(["location[*]"])"_vpack),
       "cannot use [*] expansion for this type of index"},
      {storedWith(StaticStrings::IndexFields, R"([1])"_vpack),
       "invalid index description"},
      {withoutKeys(storedDefinition(), {StaticStrings::IndexFields}),
       wrongFieldCount},
      {storedWith(StaticStrings::IndexFields, R"([])"_vpack), wrongFieldCount},
      {storedWith(StaticStrings::IndexFields, R"(["a", "b", "c"])"_vpack),
       wrongFieldCount},
  };

  for (auto const& c : cases) {
    SCOPED_TRACE(c.stored.toJson());
    EXPECT_EQ(loadIndex(c.stored.slice()), nullptr);

    auto const res = restoreFails(c.stored.slice());
    EXPECT_TRUE(IsError(res, TRI_ERROR_ARANGO_INDEX_CREATION_FAILED));
    EXPECT_THAT(std::string{res.errorMessage()},
                ::testing::HasSubstr(std::string{c.message}));

    // create generates a missing id
    if (!c.stored.slice().hasKey(StaticStrings::IndexId)) {
      continue;
    }
    auto const createRes = basics::catchVoidToResult([&] {
      bool created = false;
      std::ignore =
          freshCollection().createIndex(c.stored.slice(), created).waitAndGet();
    });
    EXPECT_TRUE(IsError(createRes, TRI_ERROR_ARANGO_INDEX_CREATION_FAILED));
    EXPECT_THAT(std::string{createRes.errorMessage()},
                ::testing::HasSubstr(std::string{c.message}));
  }
}

}  // namespace arangodb::tests
