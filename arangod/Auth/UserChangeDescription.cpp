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

#include "Auth/UserChangeDescription.h"

#include "Auth/User.h"
#include "Basics/StaticStrings.h"
#include "Basics/VelocyPackHelper.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Iterator.h>

#include <algorithm>
#include <string_view>
#include <vector>

namespace arangodb::auth {
namespace {

class ItemList {
 public:
  void add(std::string_view item) {
    if (!_out.empty()) {
      _out.append(", ");
    }
    _out.append(item);
  }

  std::optional<std::string> finish() && {
    if (_out.empty()) {
      return std::nullopt;
    }
    return std::move(_out);
  }

 private:
  std::string _out;
};

bool isEmptyData(velocypack::Slice data) {
  return data.isNone() || (data.isObject() && data.isEmptyObject());
}

// a missing value counts as different from any present one, even from null
// or an empty object: for userData such a change must show up in the audit
// trail
bool sameValue(velocypack::Slice lhs, velocypack::Slice rhs) {
  if (lhs.isNone() || rhs.isNone()) {
    return lhs.isNone() && rhs.isNone();
  }
  return basics::VelocyPackHelper::equal(lhs, rhs, false);
}

bool sameConfigData(velocypack::Slice lhs, velocypack::Slice rhs) {
  // the web UI's settings: a missing value and an empty object are no change
  // worth reporting
  if (isEmptyData(lhs) || isEmptyData(rhs)) {
    return isEmptyData(lhs) && isEmptyData(rhs);
  }
  return basics::VelocyPackHelper::equal(lhs, rhs, false);
}

velocypack::Slice attribute(velocypack::Slice object, std::string_view name) {
  return object.isObject() ? object.get(name) : velocypack::Slice::noneSlice();
}

// the attribute names of both objects, each once, in document order, those
// only in `after` last
std::vector<std::string_view> attributeNames(velocypack::Slice before,
                                             velocypack::Slice after) {
  std::vector<std::string_view> names;
  for (auto object : {before, after}) {
    if (!object.isObject()) {
      continue;
    }
    for (auto it : velocypack::ObjectIterator(object, true)) {
      auto name = it.key.stringView();
      if (std::find(names.begin(), names.end(), name) == names.end()) {
        names.push_back(name);
      }
    }
  }
  return names;
}

bool isIgnored(std::string_view name) {
  // the revision changes with every write, and database and collection
  // permissions and access tokens are switched off under RBAC
  return name == StaticStrings::RevString || name == "databases" ||
         name == "accessTokens";
}

void describeActiveChange(ItemList& items, velocypack::Slice before,
                          velocypack::Slice after) {
  if (before.isBool() && after.isBool()) {
    items.add(after.getBool() ? "active: false -> true"
                              : "active: true -> false");
  } else {
    items.add("authData.active changed");
  }
}

void describeAuthDataChange(ItemList& items, velocypack::Slice before,
                            velocypack::Slice after) {
  // the password comes first, whatever the order of the stored attributes
  if (!sameValue(attribute(before, "simple"), attribute(after, "simple"))) {
    items.add("password changed");
  }
  for (auto name : attributeNames(before, after)) {
    auto lhs = attribute(before, name);
    auto rhs = attribute(after, name);
    if (name == "simple" || sameValue(lhs, rhs)) {
      continue;
    }
    if (name == "active") {
      describeActiveChange(items, lhs, rhs);
    } else {
      items.add(absl::StrCat("authData.", name, " changed"));
    }
  }
}

}  // namespace

std::string describeNewUser(User const& user) {
  ItemList items;
  items.add(user.isActive() ? "active=true" : "active=false");
  if (!user.userData().isNone()) {
    items.add("userData set");
  }
  return std::move(items).finish().value();
}

std::optional<std::string> describeUserChange(User const& before,
                                              User const& after) {
  return describeUserDocumentChange(before.toVPackBuilder().slice(),
                                    after.toVPackBuilder().slice());
}

std::optional<std::string> describeUserDocumentChange(velocypack::Slice before,
                                                      velocypack::Slice after) {
  ItemList items;
  for (auto name : attributeNames(before, after)) {
    if (isIgnored(name)) {
      continue;
    }
    auto lhs = attribute(before, name);
    auto rhs = attribute(after, name);
    if (name == "authData") {
      describeAuthDataChange(items, lhs, rhs);
    } else if (name == "configData") {
      if (!sameConfigData(lhs, rhs)) {
        items.add("configData changed");
      }
    } else if (!sameValue(lhs, rhs)) {
      // only the name: the value might be secret
      items.add(absl::StrCat(name, " changed"));
    }
  }
  return std::move(items).finish();
}

}  // namespace arangodb::auth
