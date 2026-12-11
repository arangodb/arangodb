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

#include <cstddef>
#include <memory>
#include <vector>

#include <faiss/IndexFlat.h>
#include <faiss/IndexIVFFlat.h>

#include "gtest/gtest.h"

using namespace arangodb::vector;

namespace {

// All tests assume 2 dimensional vectors
constexpr std::size_t kDim = 2;

struct TestIvf {
  explicit TestIvf(std::vector<float> const& centroids,
                   faiss::MetricType metric = faiss::METRIC_L2)
      : quantizer(metric == faiss::METRIC_INNER_PRODUCT
                      ? std::unique_ptr<faiss::IndexFlat>(
                            new faiss::IndexFlatIP(kDim))
                      : std::unique_ptr<faiss::IndexFlat>(
                            new faiss::IndexFlatL2(kDim))) {
    auto const nlist = centroids.size() / kDim;
    quantizer->add(static_cast<faiss::idx_t>(nlist), centroids.data());
    index = std::make_unique<faiss::IndexIVFFlat>(quantizer.get(), kDim, nlist,
                                                  metric);
  }

  ListAssignments assign(std::vector<float> const& vectors) const {
    return assignToLists(*index, vectors.size() / kDim, vectors.data());
  }

  std::unique_ptr<faiss::IndexFlat> quantizer;
  std::unique_ptr<faiss::IndexIVFFlat> index;
};

// x = (1, 0) with its primary at the origin. List 1 lies on the line through
// the residual and is nearer than list 2, which is orthogonal to it.
std::vector<float> const kSoarCentroids{0.0f, 0.0f, 2.1f, 0.0f, 1.0f, 1.15f};
std::vector<float> const kSoarVector{1.0f, 0.0f};

}  // namespace

TEST(VectorIndexListAssignmentTest, primary_list_is_the_nearest_centroid) {
  TestIvf const ivf({0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 10.0f});

  auto const result = ivf.assign({9.0f, 1.0f});

  ASSERT_FALSE(result.listIds.empty());
  EXPECT_EQ(result.listIds[0], 1);
}

TEST(VectorIndexListAssignmentTest,
     vector_far_from_boundary_gets_no_secondary) {
  TestIvf const ivf({0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 10.0f});

  auto const result = ivf.assign({1.0f, 0.0f});

  EXPECT_EQ(result.listIds, (std::vector<LabelId>{0}));
  EXPECT_EQ(result.vectorIndices, (std::vector<std::size_t>{0}));
}

TEST(VectorIndexListAssignmentTest, vector_near_boundary_gets_secondary) {
  TestIvf const ivf({0.0f, 0.0f, 10.0f, 0.0f});

  auto const result = ivf.assign({4.9f, 0.0f});

  EXPECT_EQ(result.listIds, (std::vector<LabelId>{0, 1}));
  EXPECT_EQ(result.vectorIndices, (std::vector<std::size_t>{0, 0}));
}

TEST(VectorIndexListAssignmentTest, soar_prefers_orthogonal_over_nearer_list) {
  TestIvf const ivf(kSoarCentroids);

  auto const result = ivf.assign(kSoarVector);

  EXPECT_EQ(result.listIds, (std::vector<LabelId>{0, 2}));
}

TEST(VectorIndexListAssignmentTest, single_list_never_gets_secondary) {
  TestIvf const ivf({0.0f, 0.0f});

  auto const result =
      ivf.assign({100.0f, 0.0f, -100.0f, 50.0f, 0.0f, -1000.0f, 1e6f, 1e6f});

  EXPECT_EQ(result.listIds, (std::vector<LabelId>(4, 0)));
  EXPECT_EQ(result.vectorIndices, (std::vector<std::size_t>{0, 1, 2, 3}));
}

TEST(VectorIndexListAssignmentTest, inner_product_ranks_by_similarity) {
  TestIvf const ivf({1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 0.0f},
                    faiss::METRIC_INNER_PRODUCT);

  auto const result = ivf.assign({1.0f, 0.9f});

  EXPECT_EQ(result.listIds, (std::vector<LabelId>{0, 1}));
}
