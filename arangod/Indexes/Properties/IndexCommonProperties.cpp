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

#include "Indexes/Properties/IndexCommonProperties.h"

#include "Basics/Exceptions.h"
#include "Basics/VelocyPackHelper.h"

#include <absl/strings/numbers.h>
#include <velocypack/Exception.h>
#include <velocypack/Iterator.h>
#include <velocypack/Value.h>

namespace arangodb {

inspection::Status IndexCommonProperties::Transformers::Id::toSerialized(
    IndexId v, velocypack::Builder& result) const {
  result.add(velocypack::Value(std::to_string(v.id())));
  return {};
}

inspection::Status IndexCommonProperties::Transformers::Id::fromSerialized(
    velocypack::Builder const& b, IndexId& result) const {
  auto v = b.slice();
  if (v.isString()) {
    IndexId::BaseType base;
    result = absl::SimpleAtoi(v.stringView(), &base) ? IndexId{base}
                                                     : IndexId::none();
    return {};
  }
  if (!acceptNumber) {
    return {"Expecting type String"};
  }
  result = IndexId::none();
  if (v.isNumber()) {
    try {
      result = IndexId{v.getNumber<IndexId::BaseType>()};
    } catch (velocypack::Exception const&) {
      // negative or too large
    }
  }
  return {};
}

inspection::Status IndexCommonProperties::Transformers::ObjectId::toSerialized(
    std::uint64_t v, velocypack::Builder& result) {
  result.add(velocypack::Value(std::to_string(v)));
  return {};
}

inspection::Status
IndexCommonProperties::Transformers::ObjectId::fromSerialized(
    velocypack::Builder const& b, std::uint64_t& result) {
  result = basics::VelocyPackHelper::stringUInt64(b.slice());
  return {};
}

inspection::Status IndexCommonProperties::Transformers::Name::toSerialized(
    std::string const& v, velocypack::Builder& result) {
  result.add(velocypack::Value(v));
  return {};
}

inspection::Status IndexCommonProperties::Transformers::Name::fromSerialized(
    velocypack::Builder const& b, std::string& result) {
  result = basics::VelocyPackHelper::getStringValue(b.slice(), "");
  return {};
}

inspection::Status IndexCommonProperties::Transformers::Flag::toSerialized(
    bool v, velocypack::Builder& result) {
  result.add(velocypack::Value(v));
  return {};
}

inspection::Status IndexCommonProperties::Transformers::Flag::fromSerialized(
    velocypack::Builder const& b, bool& result) {
  auto v = b.slice();
  result = v.isBoolean() && v.getBoolean();
  return {};
}

inspection::Status
IndexCommonProperties::Transformers::AttributePaths::toSerialized(
    std::vector<std::vector<basics::AttributeName>> const& v,
    velocypack::Builder& result) {
  velocypack::ArrayBuilder guard(&result);
  for (auto const& path : v) {
    std::string serialized;
    basics::TRI_AttributeNamesToString(path, serialized);
    result.add(velocypack::Value(serialized));
  }
  return {};
}

inspection::Status
IndexCommonProperties::Transformers::AttributePaths::fromSerialized(
    velocypack::Builder const& b,
    std::vector<std::vector<basics::AttributeName>>& result) {
  result.clear();
  auto v = b.slice();
  if (!v.isArray()) {
    return {};
  }
  result.reserve(v.length());
  for (auto serialized : velocypack::ArrayIterator(v)) {
    if (!serialized.isString()) {
      return {"invalid index description"};
    }
    std::vector<basics::AttributeName> path;
    try {
      basics::TRI_ParseAttributeString(serialized.stringView(), path,
                                       /*allowExpansion*/ true);
    } catch (basics::Exception const& ex) {
      return {ex.what()};
    }
    result.emplace_back(std::move(path));
  }
  return {};
}

}  // namespace arangodb
