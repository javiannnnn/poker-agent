#include "abstraction/kmeans.h"

#include <omp.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>

#include "abstraction/features.h"

namespace pk {
namespace {

inline float l1_dist(const float* a, const float* b, int dim) {
  float s = 0;
  for (int i = 0; i < dim; ++i) s += std::fabs(a[i] - b[i]);
  return s;
}

inline float l2_sq(const float* a, const float* b, int dim) {
  float s = 0;
  for (int i = 0; i < dim; ++i) {
    const float x = a[i] - b[i];
    s += x * x;
  }
  return s;
}

// Metric distance in the working space (L1 on CDFs for EMD, Euclidean L2 for L2).
inline float metric_dist(const float* a, const float* b, int dim, Distance d) {
  return d == Distance::EMD ? l1_dist(a, b, dim) : std::sqrt(l2_sq(a, b, dim));
}

inline float raw_dist(const float* a, const float* b, int dim, Distance d) {
  return d == Distance::EMD ? l1_dist(a, b, dim) : l2_sq(a, b, dim);
}

void to_cdf(const float* src, float* dst, int dim) {
  float acc = 0;
  for (int j = 0; j < dim; ++j) {
    acc += src[j];
    dst[j] = acc;
  }
}

std::vector<float> make_working_data(const std::vector<float>& data, int64_t n, int dim, Distance d) {
  if (d != Distance::EMD) return data;
  std::vector<float> out(data.size());
#pragma omp parallel for schedule(static)
  for (int64_t i = 0; i < n; ++i) to_cdf(&data[i * dim], &out[i * dim], dim);
  return out;
}

uint16_t nearest_in(const std::vector<float>& centroids, int k, int dim, const float* p,
                    Distance d, float* best_dist = nullptr) {
  uint16_t best = 0;
  float bd = std::numeric_limits<float>::max();
  for (int c = 0; c < k; ++c) {
    const float dist = raw_dist(p, &centroids[static_cast<size_t>(c) * dim], dim, d);
    if (dist < bd) bd = dist, best = static_cast<uint16_t>(c);
  }
  if (best_dist) *best_dist = bd;
  return best;
}

std::vector<float> seed_plus_plus(const std::vector<float>& work, const std::vector<float>& raw,
                                  int64_t n, int dim, int k, Distance d, std::mt19937_64& rng) {
  std::vector<float> centroids;
  centroids.reserve(static_cast<size_t>(k) * dim);
  std::vector<float> work_centroids;
  work_centroids.reserve(static_cast<size_t>(k) * dim);
  std::uniform_int_distribution<int64_t> any(0, n - 1);
  auto add = [&](int64_t i) {
    centroids.insert(centroids.end(), &raw[i * dim], &raw[i * dim] + dim);
    work_centroids.insert(work_centroids.end(), &work[i * dim], &work[i * dim] + dim);
  };
  add(any(rng));
  std::vector<double> d2(n, std::numeric_limits<double>::max());
  for (int c = 1; c < k; ++c) {
    const float* last = &work_centroids[static_cast<size_t>(c - 1) * dim];
    double total = 0;
#pragma omp parallel for reduction(+ : total)
    for (int64_t i = 0; i < n; ++i) {
      const double dist = raw_dist(&work[i * dim], last, dim, d);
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

  const std::vector<float> work = make_working_data(data, n, dim, d);

  std::mt19937_64 rng(seed);
  KMeansResult r;
  r.k = k;
  r.dim = dim;
  r.centroids = seed_plus_plus(work, data, n, dim, k, d, rng);
  r.assignment.assign(n, std::numeric_limits<uint16_t>::max());

  std::vector<float> wc(static_cast<size_t>(k) * dim);
  auto sync_wc = [&]() {
    if (d == Distance::EMD) {
      for (int c = 0; c < k; ++c) to_cdf(&r.centroids[static_cast<size_t>(c) * dim], &wc[static_cast<size_t>(c) * dim], dim);
    } else {
      wc = r.centroids;
    }
  };
  sync_wc();

  // Exact Hamerly triangle-inequality bounds (in true metric space: L1 on CDFs or Euclidean L2).
  std::vector<float> u(n, std::numeric_limits<float>::max());
  std::vector<float> l(n, 0.0f);
  std::vector<float> s(k, 0.0f);
  std::vector<float> p(k, 0.0f);
  std::vector<float> old_wc(wc.size());

  const int max_t = std::max(1, omp_get_max_threads());
  std::vector<std::vector<double>> t_sum(max_t, std::vector<double>(static_cast<size_t>(k) * dim, 0.0));
  std::vector<std::vector<int64_t>> t_cnt(max_t, std::vector<int64_t>(k, 0));

  constexpr float kEps = 1e-5f;

  for (int iter = 0; iter < max_iters; ++iter) {
    r.iterations = iter + 1;

    // Compute half-distance to nearest other centroid for each cluster.
    if (iter > 0) {
#pragma omp parallel for schedule(static)
      for (int c = 0; c < k; ++c) {
        float best = std::numeric_limits<float>::max();
        const float* cc = &wc[static_cast<size_t>(c) * dim];
        for (int j = 0; j < k; ++j) {
          if (j == c) continue;
          const float dist = metric_dist(cc, &wc[static_cast<size_t>(j) * dim], dim, d);
          if (dist < best) best = dist;
        }
        s[c] = 0.5f * best * (1.0f - kEps);
      }
    }

    int64_t changed = 0;
#pragma omp parallel for schedule(static) reduction(+ : changed)
    for (int64_t i = 0; i < n; ++i) {
      const float* xi = &work[i * dim];
      uint16_t a = r.assignment[i];
      if (iter > 0) {
        const float m = std::max(s[a], l[i]);
        if (u[i] <= m) continue;
        u[i] = metric_dist(xi, &wc[static_cast<size_t>(a) * dim], dim, d) * (1.0f + kEps);
        if (u[i] <= m) continue;
      }
      uint16_t best = 0;
      float b1 = std::numeric_limits<float>::max();
      float b2 = std::numeric_limits<float>::max();
      for (int c = 0; c < k; ++c) {
        const float dist = raw_dist(xi, &wc[static_cast<size_t>(c) * dim], dim, d);
        if (dist < b1) {
          b2 = b1;
          b1 = dist;
          best = static_cast<uint16_t>(c);
        } else if (dist < b2) {
          b2 = dist;
        }
      }
      if (best != a) {
        r.assignment[i] = best;
        ++changed;
      }
      u[i] = (d == Distance::L2 ? std::sqrt(b1) : b1) * (1.0f + kEps);
      l[i] = (d == Distance::L2 ? std::sqrt(b2) : b2) * (1.0f - kEps);
    }

    // Re-seed empty clusters from the farthest points.
    std::vector<int64_t> count(k, 0);
    for (uint16_t a : r.assignment) ++count[a];
    bool reseeded = false;
    for (int c = 0; c < k; ++c) {
      if (count[c] > 0) continue;
      reseeded = true;
      const int64_t far = std::max_element(u.begin(), u.end()) - u.begin();
      --count[r.assignment[far]];
      r.assignment[far] = static_cast<uint16_t>(c);
      count[c] = 1;
      u[far] = -1.0f;  // never pick the same point twice
      std::copy(&data[far * dim], &data[far * dim] + dim, &r.centroids[static_cast<size_t>(c) * dim]);
      ++changed;
    }

    if (changed * 1000 < n || iter == max_iters - 1) break;

    old_wc = wc;

    // Parallel mean update with deterministic thread-order reduction.
    for (int t = 0; t < max_t; ++t) {
      std::fill(t_sum[t].begin(), t_sum[t].end(), 0.0);
      std::fill(t_cnt[t].begin(), t_cnt[t].end(), 0);
    }
#pragma omp parallel
    {
      const int tid = omp_get_thread_num();
      auto& ls = t_sum[tid];
      auto& lc = t_cnt[tid];
#pragma omp for schedule(static)
      for (int64_t i = 0; i < n; ++i) {
        const size_t c = r.assignment[i];
        ++lc[c];
        double* dst = &ls[c * dim];
        const float* src = &data[i * dim];
        for (int j = 0; j < dim; ++j) dst[j] += src[j];
      }
    }

    for (int c = 0; c < k; ++c) {
      int64_t cnt = 0;
      for (int t = 0; t < max_t; ++t) cnt += t_cnt[t][c];
      for (int j = 0; j < dim; ++j) {
        double s_val = 0.0;
        for (int t = 0; t < max_t; ++t) s_val += t_sum[t][static_cast<size_t>(c) * dim + j];
        r.centroids[static_cast<size_t>(c) * dim + j] = static_cast<float>(s_val / cnt);
      }
    }
    sync_wc();

    if (reseeded) {
      std::fill(u.begin(), u.end(), std::numeric_limits<float>::max());
      std::fill(l.begin(), l.end(), 0.0f);
    } else {
      int argmax_p = 0;
      float p_max1 = 0.0f, p_max2 = 0.0f;
      for (int c = 0; c < k; ++c) {
        p[c] = metric_dist(&old_wc[static_cast<size_t>(c) * dim], &wc[static_cast<size_t>(c) * dim], dim, d);
        if (p[c] > p_max1) {
          p_max2 = p_max1;
          p_max1 = p[c];
          argmax_p = c;
        } else if (p[c] > p_max2) {
          p_max2 = p[c];
        }
      }
#pragma omp parallel for schedule(static)
      for (int64_t i = 0; i < n; ++i) {
        const uint16_t a = r.assignment[i];
        u[i] += p[a];
        l[i] = std::max(0.0f, l[i] - (a == argmax_p ? p_max2 : p_max1));
      }
    }
  }
  return r;
}

uint16_t nearest(const KMeansResult& r, const float* point, Distance d) {
  if (d == Distance::EMD) {
    // Use exact EMD on original histograms (small call count or streaming assignment).
    uint16_t best = 0;
    float bd = std::numeric_limits<float>::max();
    for (int c = 0; c < r.k; ++c) {
      const float dist = emd(point, &r.centroids[static_cast<size_t>(c) * r.dim], r.dim);
      if (dist < bd) bd = dist, best = static_cast<uint16_t>(c);
    }
    return best;
  }
  return nearest_in(r.centroids, r.k, r.dim, point, d);
}

std::vector<float> precompute_centroid_cdfs(const KMeansResult& r) {
  std::vector<float> cdfs(r.centroids.size());
  for (int c = 0; c < r.k; ++c)
    to_cdf(&r.centroids[static_cast<size_t>(c) * r.dim], &cdfs[static_cast<size_t>(c) * r.dim], r.dim);
  return cdfs;
}

uint16_t nearest_emd_cdf(const std::vector<float>& centroid_cdfs, int k, int dim, const float* point) {
  float pcdf[64];
  to_cdf(point, pcdf, dim);
  uint16_t best = 0;
  float bd = std::numeric_limits<float>::max();
  for (int c = 0; c < k; ++c) {
    const float dist = l1_dist(pcdf, &centroid_cdfs[static_cast<size_t>(c) * dim], dim);
    if (dist < bd) bd = dist, best = static_cast<uint16_t>(c);
  }
  return best;
}

}  // namespace pk
