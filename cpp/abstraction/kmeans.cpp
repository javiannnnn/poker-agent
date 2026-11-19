#include "abstraction/kmeans.h"

#include <algorithm>
#include <limits>
#include <random>
#include <stdexcept>

#include "abstraction/features.h"

namespace pk {
namespace {

float distance(const float* a, const float* b, int dim, Distance d) {
  if (d == Distance::EMD) return emd(a, b, dim);
  float s = 0;
  for (int i = 0; i < dim; ++i) {
    const float x = a[i] - b[i];
    s += x * x;
  }
  return s;  // squared L2: same argmin, cheaper
}

uint16_t nearest_in(const std::vector<float>& centroids, int k, int dim, const float* p,
                    Distance d, float* best_dist = nullptr) {
  uint16_t best = 0;
  float bd = std::numeric_limits<float>::max();
  for (int c = 0; c < k; ++c) {
    const float dist = distance(p, &centroids[static_cast<size_t>(c) * dim], dim, d);
    if (dist < bd) bd = dist, best = static_cast<uint16_t>(c);
  }
  if (best_dist) *best_dist = bd;
  return best;
}

std::vector<float> seed_plus_plus(const std::vector<float>& data, int64_t n, int dim, int k,
                                  Distance d, std::mt19937_64& rng) {
  std::vector<float> centroids;
  centroids.reserve(static_cast<size_t>(k) * dim);
  std::uniform_int_distribution<int64_t> any(0, n - 1);
  auto add = [&](int64_t i) {
    centroids.insert(centroids.end(), &data[i * dim], &data[i * dim] + dim);
  };
  add(any(rng));
  std::vector<double> d2(n, std::numeric_limits<double>::max());
  for (int c = 1; c < k; ++c) {
    const float* last = &centroids[static_cast<size_t>(c - 1) * dim];
    double total = 0;
#pragma omp parallel for reduction(+ : total)
    for (int64_t i = 0; i < n; ++i) {
      const double dist = distance(&data[i * dim], last, dim, d);
      const double w = d == Distance::L2 ? dist : dist * dist;
      d2[i] = std::min(d2[i], w);
      total += d2[i];
    }
    int64_t pick = 0;
    if (total <= 0) {
      pick = any(rng);
    } else {
      double target = std::uniform_real_distribution<double>(0, total)(rng);
      while (pick < n - 1 && (target -= d2[pick]) > 0) ++pick;
    }
    add(pick);
  }
  return centroids;
}

}  // namespace

KMeansResult kmeans_fit(const std::vector<float>& data, int dim, int k, Distance d,
                        uint64_t seed, int max_iters) {
  if (dim <= 0 || data.size() % dim != 0) throw std::invalid_argument("bad data shape");
  const int64_t n = static_cast<int64_t>(data.size() / dim);
  if (k < 2 || k > n || k > 65535) throw std::invalid_argument("need 2 <= k <= n, k <= 65535");

  std::mt19937_64 rng(seed);
  KMeansResult r;
  r.k = k;
  r.dim = dim;
  r.centroids = seed_plus_plus(data, n, dim, k, d, rng);
  r.assignment.assign(n, std::numeric_limits<uint16_t>::max());
  std::vector<float> dist_to_own(n);

  for (int iter = 0; iter < max_iters; ++iter) {
    r.iterations = iter + 1;
    int64_t changed = 0;
#pragma omp parallel for reduction(+ : changed)
    for (int64_t i = 0; i < n; ++i) {
      const uint16_t a = nearest_in(r.centroids, k, dim, &data[i * dim], d, &dist_to_own[i]);
      changed += a != r.assignment[i];
      r.assignment[i] = a;
    }

    // Re-seed empty clusters from the farthest points.
    std::vector<int64_t> count(k, 0);
    for (uint16_t a : r.assignment) ++count[a];
    for (int c = 0; c < k; ++c) {
      if (count[c] > 0) continue;
      const int64_t far = std::max_element(dist_to_own.begin(), dist_to_own.end()) - dist_to_own.begin();
      --count[r.assignment[far]];
      r.assignment[far] = static_cast<uint16_t>(c);
      count[c] = 1;
      dist_to_own[far] = -1;  // never pick the same point twice
      std::copy(&data[far * dim], &data[far * dim] + dim, &r.centroids[static_cast<size_t>(c) * dim]);
      ++changed;
    }

    if (changed * 1000 < n || iter == max_iters - 1) break;

    // Serial mean update: deterministic for any thread count.
    std::vector<double> sum(static_cast<size_t>(k) * dim, 0.0);
    for (int64_t i = 0; i < n; ++i) {
      double* s = &sum[static_cast<size_t>(r.assignment[i]) * dim];
      for (int j = 0; j < dim; ++j) s[j] += data[i * dim + j];
    }
    for (int c = 0; c < k; ++c)
      for (int j = 0; j < dim; ++j)
        r.centroids[static_cast<size_t>(c) * dim + j] =
            static_cast<float>(sum[static_cast<size_t>(c) * dim + j] / count[c]);
  }
  return r;
}

uint16_t nearest(const KMeansResult& r, const float* point, Distance d) {
  return nearest_in(r.centroids, r.k, r.dim, point, d);
}

}  // namespace pk
