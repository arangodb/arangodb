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

#include "RocksDBEngine/StorageEngineDataTest.h"

#include "Aql/QueryResult.h"
#include "Basics/Exceptions.h"
#include "Basics/StaticStrings.h"
#include "Utils/CursorRepository.h"
#include "VocBase/vocbase.h"

#include <velocypack/Builder.h>
#include <velocypack/Iterator.h>
#include <velocypack/Slice.h>

#include <stop_token>

namespace arangodb::tests {

TEST_F(StorageEngineDataTest, CreatedDatabaseIsListedInInventory) {
  auto database = makeDatabase("testDatabase", 42);
  persistDatabase(*database);

  VPackBuilder builder;
  engine().getDatabases(builder);

  auto slice = builder.slice();
  ASSERT_TRUE(slice.isArray());

  bool found = false;
  for (auto db : VPackArrayIterator(slice)) {
    if (db.get("name").stringView() == "testDatabase") {
      found = true;
      EXPECT_EQ(db.get(StaticStrings::DatabaseId).stringView(), "42");
    }
  }
  EXPECT_TRUE(found) << "created database not reported by getDatabases()";
}

TEST_F(StorageEngineDataTest, CursorIsRefusedDuringSoftShutdown) {
  auto database = makeDatabase("testDatabase", 42);
  std::stop_source softShutdown;
  CursorRepository repo(*database, nullptr, nullptr, softShutdown.get_token());

  auto makeResult = [] {
    aql::QueryResult result;
    result.data = std::make_shared<VPackBuilder>();
    result.data->add(VPackSlice::emptyArraySlice());
    return result;
  };

  auto* cursor =
      repo.createFromQueryResult(makeResult(), 10, 30.0, false, false);
  ASSERT_NE(cursor, nullptr);
  repo.release(cursor);

  softShutdown
      .request_stop();  // softShutdown started, no more new cursor is accepted
  try {
    repo.createFromQueryResult(makeResult(), 10, 30.0, false, false);
    FAIL() << "expected TRI_ERROR_SHUTTING_DOWN";
  } catch (basics::Exception const& e) {
    EXPECT_EQ(e.code(), TRI_ERROR_SHUTTING_DOWN);
  }
}

}  // namespace arangodb::tests
