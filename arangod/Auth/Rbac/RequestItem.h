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

#include "Inspection/Status.h"
#include <boost/container_hash/hash.hpp>
#include <string>
#include <vector>

namespace arangodb::rbac {

struct RequestItem {
  // .action
  std::string action;
  // .resource
  std::string resource;
  // .context.parameters.attribute.values:
  std::vector<std::string> attributeValues;
  auto operator==(RequestItem const&) const -> bool = default;
};
struct RequestItems {
  std::vector<RequestItem> items;
  auto operator==(RequestItems const&) const -> bool = default;
};

// Transformer that maps a flat std::vector<std::string> to the nested JSON
// shape: { "parameters": { "attribute": { "values": [...] } } }
// This is used for the "context" field of RequestItem.
struct AttributeValuesTransformer {
  // { "values": [...] }
  struct Values {
    std::vector<std::string> values;
    template<class Inspector>
    friend auto inspect(Inspector& f, Values& x) {
      return f.object(x).fields(f.field("values", x.values));
    }
  };
  //{ "attribute": { "values": [...] } }
  struct Attribute {
    Values attribute;
    template<class Inspector>
    friend auto inspect(Inspector& f, Attribute& x) {
      return f.object(x).fields(f.field("attribute", x.attribute));
    }
  };
  // { "parameters": { "attribute": { "values": [...] } } }
  struct Parameters {
    Attribute parameters;
    template<class Inspector>
    friend auto inspect(Inspector& f, Parameters& x) {
      return f.object(x).fields(f.field("parameters", x.parameters));
    }
  };

  using MemoryType = std::vector<std::string>;
  using SerializedType = Parameters;

  inspection::Status toSerialized(MemoryType const& src,
                                  SerializedType& dst) const {
    dst.parameters.attribute.values = src;
    return {};
  }
  inspection::Status fromSerialized(SerializedType const& src,
                                    MemoryType& dst) const {
    dst = src.parameters.attribute.values;
    return {};
  }
};
template<class Inspector>
auto inspect(Inspector& f, RequestItem& v) {
  return f.object(v).fields(f.field("action", v.action),
                            f.field("resource", v.resource),
                            f.field("context", v.attributeValues)
                                .transformWith(AttributeValuesTransformer{}));
}

}  // namespace arangodb::rbac

namespace std {
template<>
struct hash<arangodb::rbac::RequestItem> {
  auto operator()(arangodb::rbac::RequestItem const& x) const noexcept
      -> size_t {
    std::size_t seed = 0;
    boost::hash_combine(seed, x.action);
    boost::hash_combine(seed, x.resource);
    // TODO currently neglected attributeValues because they don't seem to be
    // used
    return seed;
  };
};
}  // namespace std
