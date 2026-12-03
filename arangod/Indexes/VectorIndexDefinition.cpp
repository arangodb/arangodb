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

#include "VectorIndexDefinition.h"

#include "Basics/AttributeNameParser.h"
#include "Basics/StaticStrings.h"
#include "Basics/voc-errors.h"
#include "Indexes/Index.h"
#include "Indexes/IndexFactory.h"
#include "Indexes/Properties/IndexDescriptor.h"
#include "Inspection/VPack.h"
#include "VocBase/Properties/InspectContexts.h"
#include "VocBase/ticks.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Builder.h>
#include <velocypack/Slice.h>

#include <algorithm>
#include <string>

namespace arangodb {

namespace {

Result deserializeError(inspection::Status const& status) {
  return {TRI_ERROR_DESERIALIZE,
          absl::StrCat("Error while parsing VelocyPack: ", status.error(),
                       "\nPath: ", status.path())};
}

bool hasExpansion(
    std::vector<std::vector<basics::AttributeName>> const& paths) {
  return std::ranges::any_of(paths, [](auto const& path) {
    return basics::TRI_AttributeNamesHaveExpansion(path);
  });
}

}  // namespace

Result VectorIndexDefinition::normalize(velocypack::Builder& normalized,
                                        velocypack::Slice definition,
                                        bool isCreation,
                                        Database const& /*vocbase*/) const {
  TRI_ASSERT(normalized.isOpenObject());

  normalized.add(StaticStrings::IndexType,
                 velocypack::Value(Index::oldtypeName(_type)));

  // a vector index never uses index estimates
  normalized.add(StaticStrings::IndexEstimates, velocypack::Value(false));

  return IndexFactory::enhanceJsonIndexVector(definition, normalized,
                                              isCreation);
}

ResultT<IndexDescriptor> VectorIndexDefinition::parse(
    velocypack::Slice definition) const {
  VectorIndexDescriptor descriptor;
  // unknown keys are rejected inside params only
  if (auto res = velocypack::deserializeWithStatus(definition.get("params"),
                                                   descriptor.params);
      !res.ok()) {
    return deserializeError(res);
  }
  // keys no field claims, like trainingState, are dropped
  if (auto res = velocypack::deserializeWithStatus(
          definition, descriptor, {.ignoreUnknownFields = true},
          InspectInternalContext{});
      !res.ok()) {
    return deserializeError(res);
  }

  if (hasExpansion(descriptor.common.fields) ||
      hasExpansion(descriptor.storedValues)) {
    return Result{TRI_ERROR_BAD_PARAMETER,
                  "cannot use [*] expansion for this type of index"};
  }

  if (!definition.get(StaticStrings::IndexName).isString()) {
    // the default every index type gets
    auto const id = definition.get(StaticStrings::IndexId);
    descriptor.common.name = absl::StrCat(
        "idx_",
        id.isString() ? id.copyString() : std::to_string(TRI_NewTickServer()));
  }

  return IndexDescriptor{std::move(descriptor)};
}

}  // namespace arangodb
