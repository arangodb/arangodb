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

#include "VectorIndex/Ivf/ListAssignment.h"

#include "Assertions/Assert.h"
#include "Assertions/ProdAssert.h"

#include <faiss/Index.h>
#include <faiss/IndexIVF.h>
#include <faiss/impl/IDSelector.h>
#include <faiss/utils/distances.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace arangodb::vector {
namespace {

// Nearest centroids the SOAR secondary is chosen from.
constexpr std::size_t kNumCandidates = 32;

// SOAR weight for picking the secondary
constexpr float kSoarLambda = 1.0f;

// Add vector x to secondary list iff:
// (d(c_1, x) - d(c_0, x)) / |d(c_0, x)| <= kBoundaryEpsilon
constexpr float kBoundaryEpsilon = 0.35f;

static_assert(
    kSoarLambda > 0.0f && kBoundaryEpsilon > 0.0f,
    "If either of params are 0 then there is no replication happening.");

struct Centroid {
  // in other words the centroid id as well
  LabelId listId;
  // distance from the query we are inserting
  float distance;
};

// Quantizer search results for one vector, nearest first.
std::vector<Centroid> makeNearestCentroids(std::span<LabelId const> labels,
                                           std::span<float const> distances,
                                           bool similarity) {
  std::vector<Centroid> nearest;
  nearest.reserve(labels.size());
  for (std::size_t i = 0; i < labels.size() && labels[i] != -1; ++i) {
    nearest.push_back({.listId = labels[i],
                       .distance = similarity ? -distances[i] : distances[i]});
  }
  ADB_PROD_ASSERT(!nearest.empty()) << "We must find at least 1 centroid";
  return nearest;
}

bool isNearBoundary(Centroid const& first, Centroid const& second) {
  if (first.distance == 0.0f) {
    return false;
  }
  return (second.distance - first.distance) / std::abs(first.distance) <=
         kBoundaryEpsilon;
}

// Minimizes:
// L (r', r) = ||r'||^2 + lamda * ||proj_r(r')||^2 = ||r'||^2 + lambda * ((<r,
// r'>) / ||r||)^2 where r is the residual of x in primary centroid, and the r'
// is the residual of the candidate secondary centroid
std::optional<LabelId> findSoarSecondary(faiss::Index const& quantizer,
                                         std::span<Centroid const> nearest,
                                         float const* x) {
  auto const dim = static_cast<std::size_t>(quantizer.d);
  std::vector<float> centroid(dim);
  std::vector<float> residual(dim);
  quantizer.reconstruct(nearest[0].listId, centroid.data());

  // Calculate the normalized residual of primary centroid and vector x, r
  faiss::fvec_sub(dim, x, centroid.data(), residual.data());
  auto const normInverse =
      1.0f / std::sqrt(faiss::fvec_norm_L2sqr(residual.data(), dim));
  std::ranges::transform(residual, residual.begin(),
                         [&](float value) { return value * normInverse; });

  // <r', r> = <r', x - c> = <r', x> - <r', c>
  // and we calculate just <r', x> since it does not depend on the candidate
  auto const residualDotX = faiss::fvec_inner_product(residual.data(), x, dim);

  std::optional<LabelId> best;
  float bestLoss = std::numeric_limits<float>::max();
  for (auto const& candidate : nearest.subspan(1)) {
    quantizer.reconstruct(candidate.listId, centroid.data());
    auto const distance = faiss::fvec_L2sqr(x, centroid.data(), dim);
    // disqualify immediately
    if (distance >= bestLoss) {
      continue;
    }
    auto const secondTerm =
        residualDotX -
        faiss::fvec_inner_product(residual.data(), centroid.data(), dim);
    if (auto const loss = distance + kSoarLambda * secondTerm * secondTerm;
        loss < bestLoss) {
      bestLoss = loss;
      best = candidate.listId;
    }
  }
  return best;
}

std::optional<LabelId> findSecondary(faiss::Index const& quantizer,
                                     std::span<Centroid const> nearest,
                                     float const* x) {
  if (nearest.size() < 2 || !isNearBoundary(nearest[0], nearest[1])) {
    return std::nullopt;
  }
  return findSoarSecondary(quantizer, nearest, x);
}

struct QuantizerSearchResult {
  std::vector<float> distances;
  std::vector<LabelId> labels;
};

// A flat quantizer picks one of three distance kernels per search call:
// - db-parallel: n < omp threads and nlist >= max(10000, threads * 1024),
//   i.e. single inserts/removes against many lists
//   theoretically we can never enter this one i
// - BLAS: n * dim >= distance_compute_blas_threshold (128000),
//   large batches during the index build, for us this is during vector index
//   creation with data already present
// - sequential: everything else
// They round differently, so near-ties could send an insert and its remove
// to different lists. Any IDSelector forces the sequential kernel.
//
// TODO(jbajic): maybe this does not matter at all but to be on the safe side
// since we might not always produce the same primary/secondary centroids and
// could cause issues during deletion
QuantizerSearchResult searchNearestCentroids(faiss::Index const& quantizer,
                                             std::size_t n, float const* x,
                                             std::size_t k) {
  faiss::IDSelectorAll selectAll;
  faiss::SearchParameters params;
  params.sel = &selectAll;

  QuantizerSearchResult result{.distances = std::vector<float>(n * k),
                               .labels = std::vector<LabelId>(n * k)};
  quantizer.search(static_cast<faiss::idx_t>(n), x,
                   static_cast<faiss::idx_t>(k), result.distances.data(),
                   result.labels.data(), &params);
  return result;
}

}  // namespace

ListAssignments assignToLists(faiss::IndexIVF const& index, std::size_t n,
                              float const* x) {
  TRI_ASSERT(index.quantizer != nullptr) << "This is an impossible case";

  auto const& quantizer = *index.quantizer;
  auto const dim = static_cast<std::size_t>(index.d);
  auto const numberOfCentroidCandidates = std::min(kNumCandidates, index.nlist);

  auto const [distances, labels] =
      searchNearestCentroids(quantizer, n, x, numberOfCentroidCandidates);

  bool const similarity = faiss::is_similarity_metric(quantizer.metric_type);
  ListAssignments result;
  // we assume that all vectors will be replicated for reservation
  result.vectorIndices.reserve(2 * n);
  result.listIds.reserve(result.vectorIndices.capacity());
  for (std::size_t i = 0; i < n; ++i) {
    auto const nearest = makeNearestCentroids(
        std::span<LabelId const>(labels).subspan(i * numberOfCentroidCandidates,
                                                 numberOfCentroidCandidates),
        std::span<float const>(distances).subspan(
            i * numberOfCentroidCandidates, numberOfCentroidCandidates),
        similarity);

    // Primary centroid
    result.vectorIndices.push_back(i);
    result.listIds.push_back(nearest[0].listId);

    // Secondary centroid
    if (auto const secondary = findSecondary(quantizer, nearest, x + i * dim);
        secondary.has_value()) {
      result.vectorIndices.push_back(i);
      result.listIds.push_back(*secondary);
    }
  }

  return result;
}

}  // namespace arangodb::vector
