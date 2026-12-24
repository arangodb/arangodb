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
#include "Indexes/IndexType.h"
#include "Indexes/Properties/IndexCommonProperties.h"
#include "VectorIndex/Definition.h"
#include "VocBase/Properties/InspectContexts.h"

#include <velocypack/Builder.h>

#include <string_view>
#include <vector>

namespace arangodb {

struct VectorIndexDescriptor {
  static constexpr std::string_view name = "vector";
  static constexpr IndexType type = IndexType::Vector;

  IndexCommonProperties common;
  vector::UserDefinition params;
  std::vector<std::vector<basics::AttributeName>> storedValues;
  // only markers before 3.12.9 have it
  velocypack::Builder trainedData;
};

template<class Inspector>
auto inspect(Inspector& f, VectorIndexDescriptor& d) {
  return f.object(d).fields(
      f.embedFields(d.common), f.field("params", d.params),
      f.field(StaticStrings::IndexStoredValues, d.storedValues)
          .transformWith(IndexCommonProperties::Transformers::AttributePaths{})
          .fallback(f.keep()),
      f.field("trainedData", d.trainedData).fallback(f.keep()).when([&d] {
        // an empty Builder would be saved as a None byte
        return isInternalContext<Inspector> &&
                       (Inspector::isLoading || !d.trainedData.isEmpty())
                   ? inspection::FieldCondition::Process
                   : inspection::FieldCondition::Ignore;
      }));
}

}  // namespace arangodb
