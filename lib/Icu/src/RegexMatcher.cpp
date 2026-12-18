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

#include "Icu/RegexMatcher.h"

#include "Basics/Exceptions.h"
#include "Basics/ICancellationToken.h"
#include "Basics/voc-errors.h"

#include <unicode/stringpiece.h>
#include <unicode/unistr.h>
#include <unicode/utypes.h>

namespace arangodb::icu_utils {
namespace {

Result check(UErrorCode status) {
  if (status == U_MEMORY_ALLOCATION_ERROR) {
    throw std::bad_alloc();
  }
  if (status == U_REGEX_STOPPED_BY_CALLER) {
    THROW_ARANGO_EXCEPTION(TRI_ERROR_QUERY_KILLED);
  }
  if (U_FAILURE(status)) {
    return Result(TRI_ERROR_ARANGO_ICU_ERROR, u_errorName(status));
  }
  return {};
}

icu_64_64::UnicodeString toUnicode(std::string_view s) {
  return icu_64_64::UnicodeString::fromUTF8(
      icu_64_64::StringPiece(s.data(), static_cast<int32_t>(s.size())));
}

}  // namespace

RegexMatcher::RegexMatcher(std::unique_ptr<icu_64_64::RegexMatcher> m)
    : _matcher(std::move(m)) {
  UErrorCode status = U_ZERO_ERROR;
  _matcher->setMatchCallback(
      [](void const* context, int32_t steps) -> UBool {
        auto ctx = static_cast<MatchCallbackContext const*>(context);
        TRI_ASSERT(ctx != nullptr);
        if (ctx) {
          if (ctx->cancellationToken && ctx->cancellationToken->killed()) {
            return false;
          }
          if (ctx->stepLimit > 0 && steps > ctx->stepLimit) {
            return false;
          }
        }
        return true;
      },
      &this->_callbackContext, status);
  // TODO: status not tested?
  // TODO: need to set findCallback too?
}

std::unique_ptr<RegexMatcher> RegexMatcher::create(std::string const& pattern) {
  UErrorCode status = U_ZERO_ERROR;
  auto m = std::make_unique<icu_64_64::RegexMatcher>(
      icu_64_64::UnicodeString::fromUTF8(pattern), 0, status);
  if (status == U_MEMORY_ALLOCATION_ERROR) {
    throw std::bad_alloc();
  }
  if (U_FAILURE(status)) {
    return nullptr;
  }
  return std::unique_ptr<RegexMatcher>(new RegexMatcher(std::move(m)));
}

std::unique_ptr<RegexMatcher> RegexMatcher::clone() const {
  UErrorCode status = U_ZERO_ERROR;
  std::unique_ptr<icu_64_64::RegexMatcher> m(
      _matcher->pattern().matcher(status));
  if (status == U_MEMORY_ALLOCATION_ERROR) {
    throw std::bad_alloc();
  }
  if (m == nullptr || U_FAILURE(status)) {
    // cloned RegexMatcher just reuses already compiled pattern (pattern() func)
    // so this if block should not happen
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_INTERNAL, u_errorName(status));
  }
  return std::unique_ptr<RegexMatcher>(new RegexMatcher(std::move(m)));
}

void RegexMatcher::abortWhenKilled(ICancellationToken const* token) {
  _callbackContext.cancellationToken = token;
}

ResultT<bool> RegexMatcher::matches(std::string_view value) {
  // crude limit: if matching exceeds a quadratic number of steps in the input,
  // abort
  _callbackContext.stepLimit = value.length() * value.length();
  _input = toUnicode(value);
  _matcher->reset(_input);
  UErrorCode status = U_ZERO_ERROR;
  bool matched = _matcher->matches(status);
  if (auto res = check(status); res.fail()) {
    return res;
  }
  return matched;
}

ResultT<bool> RegexMatcher::find(std::string_view value) {
  _callbackContext.stepLimit = value.length() * value.length();
  _input = toUnicode(value);
  _matcher->reset(_input);
  UErrorCode status = U_ZERO_ERROR;
  bool found = _matcher->find(status);
  if (auto res = check(status); res.fail()) {
    return res;
  }
  return found;
}

int32_t RegexMatcher::groupCount() const { return _matcher->groupCount(); }

ResultT<std::string> RegexMatcher::group(int32_t i) {
  UErrorCode status = U_ZERO_ERROR;
  icu_64_64::UnicodeString g = _matcher->group(i, status);
  if (auto res = check(status); res.fail()) {
    return res;
  }
  std::string utf8;
  g.toUTF8String(utf8);
  return utf8;
}

ResultT<std::string> RegexMatcher::replaceAll(std::string_view value,
                                              std::string_view replacement) {
  _input = toUnicode(value);
  _matcher->reset(_input);
  UErrorCode status = U_ZERO_ERROR;
  icu_64_64::UnicodeString r = toUnicode(replacement);
  icu_64_64::UnicodeString result = _matcher->replaceAll(r, status);
  if (auto res = check(status); res.fail()) {
    return res;
  }
  std::string utf8;
  result.toUTF8String(utf8);
  return utf8;
}

ResultT<int32_t> RegexMatcher::split(icu_64_64::UnicodeString const& value,
                                     icu_64_64::UnicodeString* out,
                                     int32_t capacity) {
  UErrorCode status = U_ZERO_ERROR;
  int32_t count = _matcher->split(value, out, capacity, status);
  if (auto res = check(status); res.fail()) {
    return res;
  }
  return count;
}

}  // namespace arangodb::icu_utils
