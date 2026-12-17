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

#include "VectorIndex/Search/VectorReadBatch.h"

#include <cstddef>
#include <vector>

namespace faiss {
struct IndexIVF;
}

namespace arangodb::vector {

// This can be represented as std::map<LabelId, std::vector<VectorId>>
// but this flat structure is kept since it conforms ot the faiss api
// and we can just reuse the std::vector of listIds and vectorIndices
// and pass it down to faiss without rebuilds
struct ListAssignments {
  std::vector<LabelId> listIds;
  std::vector<std::size_t> vectorIndices;
};

// Assigns batches of vectors to one or two lists
ListAssignments assignToLists(faiss::IndexIVF const& index, std::size_t n,
                              float const* x);

}  // namespace arangodb::vector
