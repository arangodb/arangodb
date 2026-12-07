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
#include "Basics/VelocyPackHelper.h"

#include <string_view>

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

bool sameData(velocypack::Slice lhs, velocypack::Slice rhs) {
  // a missing value and an empty object are no change worth reporting
  if (isEmptyData(lhs) || isEmptyData(rhs)) {
    return isEmptyData(lhs) && isEmptyData(rhs);
  }
  return basics::VelocyPackHelper::equal(lhs, rhs, false);
}

// for userData even a change between a missing value, null and an empty
// object must show up in the audit trail
bool identicalData(velocypack::Slice lhs, velocypack::Slice rhs) {
  if (lhs.isNone() || rhs.isNone()) {
    return lhs.isNone() && rhs.isNone();
  }
  return basics::VelocyPackHelper::equal(lhs, rhs, false);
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
  ItemList items;
  if (before.passwordHash() != after.passwordHash() ||
      before.passwordSalt() != after.passwordSalt() ||
      before.passwordMethod() != after.passwordMethod()) {
    items.add("password changed");
  }
  if (before.isActive() != after.isActive()) {
    items.add(after.isActive() ? "active: false -> true"
                               : "active: true -> false");
  }
  if (!identicalData(before.userData(), after.userData())) {
    items.add("userData changed");
  }
  if (!sameData(before.configData(), after.configData())) {
    items.add("configData changed");
  }
  return std::move(items).finish();
}

}  // namespace arangodb::auth
