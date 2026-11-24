#pragma once

#include <cstdint>
#include <vector>

namespace pk {

enum class Distance { L2, EMD };

struct KMeansResult {
  int k = 0, dim = 0;
  std::vector<float> centroids;       // k * dim
  std::vector<uint16_t> assignment;   // one per fitted point
  int iterations = 0;
};

// k-means++ seeding then Lloyd iterations (stops at max_iters or < 0.1% of points
// changing). Centroids are coordinate-wise means. Empty clusters are re-seeded from
// the point farthest from its centroid. Requires 2 <= k <= n and k <= 65535.
KMeansResult kmeans_fit(const std::vector<float>& data, int dim, int k, Distance d,
                        uint64_t seed, int max_iters = 100);

// Lowest-index nearest centroid.
uint16_t nearest(const KMeansResult& r, const float* point, Distance d);

// Fast batch/streaming nearest-centroid helper for EMD using precomputed centroid CDFs.
std::vector<float> precompute_centroid_cdfs(const KMeansResult& r);
uint16_t nearest_emd_cdf(const std::vector<float>& centroid_cdfs, int k, int dim, const float* point);

}  // namespace pk
