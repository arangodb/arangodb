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

#include "gtest/gtest.h"

#include "Auth/Rbac/ServiceImpl.h"

#include <array>
#include <ranges>

using namespace arangodb;

namespace {

struct MockCache : rbac::Cache {
  Result result = {};
  bool nextLookup = true;
  std::vector<rbac::RequestItem> lastItems;
  std::string lastJwtToken;
  int calls = 0;

  auto lookup(rbac::JwtToken const& token, rbac::RequestItems const& items)
      -> ResultT<std::unordered_map<rbac::RequestItem, bool>> override {
    ++calls;
    lastJwtToken = token.jwtToken;
    lastItems = items.items;
    if (not result.ok()) {
      return result;
    }
    auto response = std::unordered_map<rbac::RequestItem, bool>{};
    for (auto const& item : items.items) {
      response.emplace(item, nextLookup);
    }
    return {response};
  }
  auto refresh() -> async<size_t> override { co_return size_t{0}; }
  auto gc() -> size_t override { return 0; }
  auto size() -> size_t override { return 0; }
};

auto constexpr testToken = "eyJhbGciOiJFUzI1NiIsInR5cCI6IkpXVCJ9.test";

// Helper: build a ServiceImpl over a fresh MockBackend, keeping a raw pointer
// to the mock for inspection after the move.
struct CheckFixture {
  MockCache* mock;
  rbac::ServiceImpl svc;

  static CheckFixture make() {
    auto cache = std::make_unique<MockCache>();
    auto* raw = cache.get();
    return CheckFixture{raw, rbac::ServiceImpl{std::move(cache)}};
  }
};

}  // namespace

// ---------------------------------------------------------------------------
// check(): translates ActionResource pairs into backend RequestItems using the
// new "db:<Action>" + typed-resource wire vocabulary, sends them as one batch,
// and maps the aggregate effect to a Result.
// ---------------------------------------------------------------------------

TEST(RbacServiceImplCheckTest, translatesDatabaseRead) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::Read, rbac::resources::Database{.name = "mydb"}}};
  auto r = f.svc.check({testToken}, queries);
  EXPECT_TRUE(r.ok());
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:Read");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:database:mydb");
  EXPECT_EQ(f.mock->lastJwtToken, testToken);
}

TEST(RbacServiceImplCheckTest, translatesUpdateQueryProperties) {
  auto f = CheckFixture::make();
  std::array queries{
      rbac::ActionResource{rbac::Action::UpdateQueryProperties,
                           rbac::resources::Database{.name = "mydb"}}};
  auto r = f.svc.check({testToken}, queries);
  EXPECT_TRUE(r.ok());
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:UpdateQueryProperties");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:database:mydb");
}

TEST(RbacServiceImplCheckTest, translatesCollectionCreate) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::Create,
      rbac::resources::Collection{.db = "mydb", .name = "c"}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:Create");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:collection:mydb:c");
}

TEST(RbacServiceImplCheckTest, translatesViewDrop) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::Drop, rbac::resources::View{.db = "mydb", .name = "v"}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:Drop");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:view:mydb:v");
}

TEST(RbacServiceImplCheckTest, translatesAnalyzerWriteMeta) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::WriteMeta,
      rbac::resources::Analyzer{.db = "mydb", .name = "a"}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:WriteMeta");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:analyzer:mydb:a");
}

TEST(RbacServiceImplCheckTest, translatesCollectionWriteData) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::WriteData,
      rbac::resources::Collection{.db = "mydb", .name = "c"}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:WriteData");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:collection:mydb:c");
}

TEST(RbacServiceImplCheckTest, translatesGraphRead) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::Read, rbac::resources::Graph{.db = "mydb", .name = "g"}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:Read");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:graph:mydb:g");
}

TEST(RbacServiceImplCheckTest, translatesUserRead) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::Read, rbac::resources::User{.name = "alice"}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:user:alice");
}

TEST(RbacServiceImplCheckTest, translatesUseApiVersion) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::UseApiVersion,
      rbac::resources::ApiVersion{.version = arangodb::ApiVersion::V1}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:UseApiVersion");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:apiversion:v1");
}

TEST(RbacServiceImplCheckTest, translatesUseApiVersionOne) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::UseApiVersion,
      rbac::resources::ApiVersion{.version = arangodb::ApiVersion::V1}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:UseApiVersion");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:apiversion:v1");
}

TEST(RbacServiceImplCheckTest, translatesUseApiVersionExperimental) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{
      rbac::Action::UseApiVersion,
      rbac::resources::ApiVersion{.version =
                                      arangodb::ApiVersion::Experimental}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:UseApiVersion");
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:apiversion:experimental");
}

TEST(RbacServiceImplCheckTest, adminActionHasNoResource) {
  auto f = CheckFixture::make();
  std::array queries{rbac::ActionResource{rbac::Action::AdminQueryCache,
                                          rbac::resources::NoResource{}}};
  f.svc.check({testToken}, queries);
  ASSERT_EQ(f.mock->lastItems.size(), 1u);
  EXPECT_EQ(f.mock->lastItems[0].action, "db:AdminQueryCache");
  EXPECT_EQ(f.mock->lastItems[0].resource, "");
}

TEST(RbacServiceImplCheckTest, sendsWholeBatchInOrder) {
  auto f = CheckFixture::make();
  std::array queries{
      rbac::ActionResource{rbac::Action::Create,
                           rbac::resources::Graph{.db = "mydb", .name = "g"}},
      rbac::ActionResource{
          rbac::Action::Create,
          rbac::resources::Collection{.db = "mydb", .name = "c1"}},
      rbac::ActionResource{
          rbac::Action::Read,
          rbac::resources::Collection{.db = "mydb", .name = "c2"}}};
  f.svc.check({testToken}, queries);
  EXPECT_EQ(f.mock->calls, 1);  // one batch, one round-trip
  ASSERT_EQ(f.mock->lastItems.size(), 3u);
  EXPECT_EQ(f.mock->lastItems[0].resource, "db:graph:mydb:g");
  EXPECT_EQ(f.mock->lastItems[1].resource, "db:collection:mydb:c1");
  EXPECT_EQ(f.mock->lastItems[2].resource, "db:collection:mydb:c2");
}

TEST(RbacServiceImplCheckTest, allowReturnsOk) {
  auto f = CheckFixture::make();
  f.mock->nextLookup = true;
  std::array queries{rbac::ActionResource{
      rbac::Action::Read, rbac::resources::Database{.name = "mydb"}}};
  EXPECT_TRUE(f.svc.check({testToken}, queries).ok());
}

TEST(RbacServiceImplCheckTest, denyReturnsForbiddenWithMessage) {
  auto f = CheckFixture::make();
  f.mock->nextLookup = false;
  std::array queries{rbac::ActionResource{
      rbac::Action::Read, rbac::resources::Database{.name = "mydb"}}};
  auto r = f.svc.check({testToken}, queries);
  EXPECT_EQ(r.errorNumber(), TRI_ERROR_FORBIDDEN);
  EXPECT_EQ(
      r.errorMessage(),
      std::format(
          "Failed to read database 'mydb'. insufficient permissions for {}",
          inspection::json(std::vector<rbac::RequestItem>{
              {.action = "db:Read", .resource = "db:database:mydb"}})));
}

TEST(RbacServiceImplCheckTest, backendErrorIsThrown) {
  auto f = CheckFixture::make();
  f.mock->result = Result{TRI_ERROR_INTERNAL, "backend failure"};
  std::array queries{rbac::ActionResource{
      rbac::Action::Read, rbac::resources::Database{.name = "mydb"}}};
  EXPECT_THROW((f.svc.check({testToken}, queries)), basics::Exception);
}

TEST(RbacServiceImplCheckTest, emptyBatchIsOkWithoutBackendCall) {
  auto f = CheckFixture::make();
  auto r = f.svc.check({testToken}, {});
  EXPECT_TRUE(r.ok());
  EXPECT_EQ(f.mock->calls, 0);  // no round-trip for an empty batch
}
