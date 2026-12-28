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

#pragma once

#include "RocksDBEngine/StorageEngineIndexTest.h"

#include "Basics/Exceptions.h"
#include "Basics/StaticStrings.h"
#include "RocksDBEngine/RocksDBColumnFamilyManager.h"
#include "RocksDBEngine/RocksDBIndex.h"
#include "StorageEngine/PhysicalCollection.h"
#include "VelocypackUtils/VelocyPackStringLiteral.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/Properties/CollectionDescriptor.h"
#include "VocBase/vocbase.h"

#include <velocypack/Builder.h>
#include <velocypack/Collection.h>
#include <velocypack/Slice.h>

#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace arangodb::tests {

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

template<typename... Flags>
VPackBuilder toVPack(Index const& index, Flags... flags) {
  VPackBuilder builder;
  index.toVelocyPack(builder, Index::makeFlags(flags...));
  return builder;
}

inline bool usesColumnFamily(Index const& index,
                             RocksDBColumnFamilyManager::Family family) {
  return dynamic_cast<RocksDBIndex const&>(index).columnFamily() ==
         RocksDBColumnFamilyManager::get(family);
}

class StorageEngineIndexStartupRestoreCreateTest
    : public StorageEngineIndexTest {
 protected:
  // reuses _collection's id and objectIds, dropping a copy unmaps the original
  std::shared_ptr<Index> loadIndex(VPackSlice marker) {
    using velocypack::operator""_vpack;
    auto const primary = R"({
      "id": "0",
      "type": "primary",
      "fields": ["_key"]
    })"_vpack;
    VPackBuilder stored;
    {
      VPackObjectBuilder guard(&stored);
      stored.add(StaticStrings::Id,
                 VPackValue(std::to_string(_collection->id().id())));
      stored.add(StaticStrings::DataSourceName,
                 VPackValue(_collection->name()));
      VPackArrayBuilder indexes(&stored, StaticStrings::Indexes);
      stored.add(primary);
      stored.add(marker);
    }
    auto const& loaded = _loaded.emplace_back(_database->createCollectionObject(
        CollectionDescriptor::fromVelocyPack(stored.slice()),
        /*isAStub*/ false));
    for (auto const& index : loaded->getPhysical()->getAllIndexes()) {
      if (index->type() != IndexType::Primary) {
        return index;
      }
    }
    return nullptr;
  }

  // a restore without the handler's rewrite of deprecated types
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

  // on one collection a second create would return the first index
  std::shared_ptr<Index> makeFreshIndex(VPackSlice definition) {
    bool created = false;
    auto index =
        freshCollection().createIndex(definition, created).waitAndGet();
    EXPECT_TRUE(created);
    return index;
  }

  Result createFails(LogicalCollection& collection, VPackSlice definition) {
    return basics::catchVoidToResult([&] {
      bool created = false;
      std::ignore = collection.createIndex(definition, created).waitAndGet();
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

}  // namespace arangodb::tests
