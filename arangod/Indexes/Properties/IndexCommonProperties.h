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

#include "Basics/AttributeNameParser.h"
#include "Basics/StaticStrings.h"
#include "Inspection/Status.h"
#include "Inspection/Types.h"
#include "VocBase/Identifiers/IndexId.h"
#include "VocBase/Properties/InspectContexts.h"

#include <velocypack/Builder.h>
#include <velocypack/Slice.h>

#include <cstdint>
#include <string>
#include <vector>

namespace arangodb {

struct IndexCommonProperties {
  // persisted definitions must always load
  struct Transformers {
    // 0 is the primary index, so unreadable ids become none
    struct Id {
      using MemoryType = IndexId;
      using SerializedType = velocypack::Builder;

      bool acceptNumber{false};

      inspection::Status toSerialized(MemoryType v,
                                      SerializedType& result) const;
      inspection::Status fromSerialized(SerializedType const& v,
                                        MemoryType& result) const;
    };

    // 0 makes the engine assign a new one
    struct ObjectId {
      using MemoryType = std::uint64_t;
      using SerializedType = velocypack::Builder;

      static inspection::Status toSerialized(MemoryType v,
                                             SerializedType& result);
      static inspection::Status fromSerialized(SerializedType const& v,
                                               MemoryType& result);
    };

    struct Name {
      using MemoryType = std::string;
      using SerializedType = velocypack::Builder;

      static inspection::Status toSerialized(MemoryType const& v,
                                             SerializedType& result);
      static inspection::Status fromSerialized(SerializedType const& v,
                                               MemoryType& result);
    };

    struct Flag {
      using MemoryType = bool;
      using SerializedType = velocypack::Builder;

      static inspection::Status toSerialized(MemoryType v,
                                             SerializedType& result);
      static inspection::Status fromSerialized(SerializedType const& v,
                                               MemoryType& result);
    };

    // allows [*], parse rejects it for types that don't
    struct AttributePaths {
      using MemoryType = std::vector<std::vector<basics::AttributeName>>;
      using SerializedType = velocypack::Builder;

      static inspection::Status toSerialized(MemoryType const& v,
                                             SerializedType& result);
      static inspection::Status fromSerialized(SerializedType const& v,
                                               MemoryType& result);
    };
  };

  IndexId id{IndexId::none()};
  std::string name;
  std::uint64_t objectId{0};
  std::vector<std::vector<basics::AttributeName>> fields;
  bool unique{false};
  bool sparse{false};

  // same codes and messages as Index::parseFields
  static std::vector<std::vector<basics::AttributeName>> parsePaths(
      velocypack::Slice paths, bool allowExpansion);

  // only a string id is used, as in defaultIndexName
  static std::string defaultName(velocypack::Slice definition);

  bool operator==(IndexCommonProperties const&) const = default;
};

template<class Inspector>
auto inspect(Inspector& f, IndexCommonProperties& props) {
  using Transformers = IndexCommonProperties::Transformers;
  constexpr auto idTransformer =
      Transformers::Id{.acceptNumber = isInternalContext<Inspector>};

  return f.object(props).fields(
      f.field(StaticStrings::IndexId, props.id)
          .transformWith(idTransformer)
          .fallback(f.keep()),
      f.field(StaticStrings::IndexName, props.name)
          .transformWith(Transformers::Name{})
          .fallback(f.keep()),
      internalFieldRejectingUserInput(f, StaticStrings::ObjectId,
                                      props.objectId)
          .transformWith(Transformers::ObjectId{}),
      f.field(StaticStrings::IndexFields, props.fields)
          .transformWith(Transformers::AttributePaths{})
          .fallback(f.keep()),
      f.field(StaticStrings::IndexUnique, props.unique)
          .transformWith(Transformers::Flag{})
          .fallback(f.keep()),
      f.field(StaticStrings::IndexSparse, props.sparse)
          .transformWith(Transformers::Flag{})
          .fallback(f.keep()));
}

}  // namespace arangodb
