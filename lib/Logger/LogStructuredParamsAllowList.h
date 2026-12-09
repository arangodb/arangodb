////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2024 ArangoDB GmbH, Cologne, Germany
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

#include <frozen/string.h>
#include <frozen/unordered_set.h>

namespace arangodb::structuredParams {
// the parameters will be converted to lowercase when parsed, so the allow list
// is in lowercase too
static constexpr char DatabaseName[] = "database";
static constexpr char QueryId[] = "queryid";
static constexpr char UrlName[] = "url";
static constexpr char UserName[] = "username";
static constexpr char ClientAddress[] = "client-address";
constexpr auto allowList = frozen::make_unordered_set<frozen::string>(
    {DatabaseName, QueryId, UserName, UrlName, ClientAddress});
// shown in every security event whenever present, independent of the
// parameters enabled above, so that security events always say on whose
// behalf, for which request and from where they happened
constexpr auto securityEventParams = frozen::make_unordered_set<frozen::string>(
    {UserName, UrlName, ClientAddress});
}  // namespace arangodb::structuredParams
