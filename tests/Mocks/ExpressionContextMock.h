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

#pragma once

#include "Aql/AqlValue.h"
#include "Aql/ExpressionContext.h"

#include <gmock/gmock.h>

#include <string_view>

namespace arangodb::tests::mocks {

struct ExpressionContextMock : aql::ExpressionContext {
  MOCK_METHOD(aql::AqlValue, getVariableValue,
              (aql::Variable const*, bool, bool&), (const, override));
  MOCK_METHOD(void, registerWarning, (ErrorCode, std::string_view), (override));
  MOCK_METHOD(void, registerError, (ErrorCode, std::string_view), (override));
  MOCK_METHOD(icu_utils::RegexMatcher*, buildRegexMatcher,
              (std::string_view, bool), (override));
  MOCK_METHOD(icu_utils::RegexMatcher*, buildLikeMatcher,
              (std::string_view, bool), (override));
  MOCK_METHOD(icu_utils::RegexMatcher*, buildSplitMatcher,
              (aql::AqlValue, velocypack::Options const*, bool&), (override));
  MOCK_METHOD(ValidatorBase*, buildValidator, (velocypack::Slice), (override));
  MOCK_METHOD(Database&, vocbase, (), (const, override));
  MOCK_METHOD(transaction::Methods&, trx, (), (const, override));
  MOCK_METHOD(bool, killed, (), (const, override));
  MOCK_METHOD(void, setVariable, (aql::Variable const*, velocypack::Slice),
              (override));
  MOCK_METHOD(void, clearVariable, (aql::Variable const*),
              (noexcept, override));
};

}  // namespace arangodb::tests::mocks
