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

#include "RestHandler/RestVocbaseBaseHandler.h"

using arangodb::RestVocbaseBaseHandler;
using arangodb::rest::RequestType;

TEST(RestVocbaseBaseHandlerTest, documentOperationName_maps_crud_methods) {
  EXPECT_EQ("read",
            RestVocbaseBaseHandler::documentOperationName(RequestType::GET));
  EXPECT_EQ("read",
            RestVocbaseBaseHandler::documentOperationName(RequestType::HEAD));
  EXPECT_EQ("insert",
            RestVocbaseBaseHandler::documentOperationName(RequestType::POST));
  EXPECT_EQ("replace",
            RestVocbaseBaseHandler::documentOperationName(RequestType::PUT));
  EXPECT_EQ("update",
            RestVocbaseBaseHandler::documentOperationName(RequestType::PATCH));
  EXPECT_EQ("remove", RestVocbaseBaseHandler::documentOperationName(
                          RequestType::DELETE_REQ));
}

TEST(RestVocbaseBaseHandlerTest, documentOperationName_rejects_other_methods) {
  EXPECT_EQ("illegal", RestVocbaseBaseHandler::documentOperationName(
                           RequestType::OPTIONS));
  EXPECT_EQ("illegal", RestVocbaseBaseHandler::documentOperationName(
                           RequestType::ILLEGAL));
}
