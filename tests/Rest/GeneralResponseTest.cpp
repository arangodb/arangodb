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

#include "Basics/voc-errors.h"
#include "Rest/CommonDefines.h"
#include "Rest/GeneralResponse.h"

using namespace arangodb;
using arangodb::rest::ResponseCode;

TEST(GeneralResponseTest, HttpErrorsMapToMatchingResponseCodes) {
  EXPECT_EQ(ResponseCode::BAD,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_BAD_PARAMETER));
  EXPECT_EQ(ResponseCode::UNAUTHORIZED,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_UNAUTHORIZED));
  EXPECT_EQ(ResponseCode::FORBIDDEN,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_FORBIDDEN));
  EXPECT_EQ(ResponseCode::NOT_FOUND,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_NOT_FOUND));
  EXPECT_EQ(ResponseCode::METHOD_NOT_ALLOWED,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_METHOD_NOT_ALLOWED));
  EXPECT_EQ(ResponseCode::NOT_ACCEPTABLE,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_NOT_ACCEPTABLE));
  EXPECT_EQ(ResponseCode::REQUEST_TIMEOUT,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_REQUEST_TIMEOUT));
  EXPECT_EQ(ResponseCode::CONFLICT,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_CONFLICT));
  EXPECT_EQ(ResponseCode::GONE,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_GONE));
  EXPECT_EQ(ResponseCode::PRECONDITION_FAILED,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_PRECONDITION_FAILED));
  EXPECT_EQ(ResponseCode::ENHANCE_YOUR_CALM,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_ENHANCE_YOUR_CALM));
  EXPECT_EQ(ResponseCode::SERVER_ERROR,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_SERVER_ERROR));
  EXPECT_EQ(ResponseCode::NOT_IMPLEMENTED,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_NOT_IMPLEMENTED));
  EXPECT_EQ(ResponseCode::SERVICE_UNAVAILABLE,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_SERVICE_UNAVAILABLE));
  EXPECT_EQ(ResponseCode::GATEWAY_TIMEOUT,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_GATEWAY_TIMEOUT));
  EXPECT_EQ(ResponseCode::BAD,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_CORRUPTED_JSON));
  EXPECT_EQ(ResponseCode::BAD,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_SUPERFLUOUS_SUFFICES));
  EXPECT_EQ(ResponseCode::BAD,
            GeneralResponse::responseCode(TRI_ERROR_HTTP_API_VERSION_MISMATCH));
}
