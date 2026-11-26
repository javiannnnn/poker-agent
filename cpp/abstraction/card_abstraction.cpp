#include "abstraction/card_abstraction.h"

#include <omp.h>
#ifdef __linux__
#include <sys/mman.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>

#include "abstraction/features.h"
#include "abstraction/kmeans.h"
#include "abstraction/river_table.h"

namespace pk {
namespace fs = std::filesystem;
namespace {

constexpr const char* kBucketFile[4] = {nullptr, "flop.u16", "turn.u16", "river.u16"};

std::vector<uint64_t> sample_indices(uint64_t n, uint64_t max_sample, std::mt19937_64& rng) {
  std::vector<uint64_t> idx;
  if (n <= max_sample) {
    idx.resize(n);
    for (uint64_t i = 0; i < n; ++i) idx[i] = i;
    return idx;
  }
  std::uniform_int_distribution<uint64_t> pick(0, n - 1);
  idx.resize(max_sample);
  for (auto& i : idx) i = pick(rng);
  std::sort(idx.begin(), idx.end());
  idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
  return idx;
}

bool all_finite(const float* f, int dim) {
  for (int j = 0; j < dim; ++j)
    if (!std::isfinite(f[j])) return false;
  return true;
}

std::vector<uint16_t> read_u16(const fs::path& p, uint64_t n) {
  if (!fs::exists(p) || fs::file_size(p) != n * 2)
    throw std::runtime_error(p.string() + ": missing or wrong size");
  std::vector<uint16_t> v;
  v.reserve(n);
#ifdef __linux__
  if (n * sizeof(uint16_t) >= (2u << 20)) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(v.data());
    const uintptr_t aligned = addr & ~uintptr_t{4095};
    const size_t len = (addr - aligned) + n * sizeof(uint16_t);
    madvise(reinterpret_cast<void*>(aligned), len, MADV_HUGEPAGE);
  }
#endif
  v.resize(n);
  std::ifstream f(p, std::ios::binary);
  f.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(n * 2));
  if (!f) throw std::runtime_error("failed to read " + p.string());
  return v;
}

std::array<int, 4> read_meta_k(const fs::path& dir) {
  std::ifstream f(dir / "meta.json");
  if (!f) throw std::runtime_error((dir / "meta.json").string() + ": missing");
  std::stringstream ss;
  ss << f.rdbuf();
  const std::string text = ss.str();
  std::smatch m;
  static const std::regex re(R"re("k"\s*:\s*\[\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\])re");
  if (!std::regex_search(text, m, re)) throw std::runtime_error("meta.json: no k array");
  return {std::stoi(m[1]), std::stoi(m[2]), std::stoi(m[3]), std::stoi(m[4])};
}

void log_sizes(std::ostream& log, const char* street, const std::vector<uint16_t>& b, int k) {
  std::vector<uint64_t> count(k, 0);
  for (uint16_t x : b) ++count[x];
  auto [lo, hi] = std::minmax_element(count.begin(), count.end());
  log << street << ": " << b.size() << " indices, bucket sizes " << *lo << ".." << *hi << "\n";
}

}  // namespace

std::vector<uint16_t> cluster_street(uint64_t n, int dim, int k, Distance d, const FeatureFn& feat,
                                     std::mt19937_64& rng, uint64_t seed, uint64_t max_sample) {
  if (dim > kHistBins) throw std::invalid_argument("feature dim exceeds streaming buffer");
  const auto sample = sample_indices(n, max_sample, rng);
  std::vector<float> data(sample.size() * dim);
  bool bad = false;
#pragma omp parallel for schedule(dynamic, 1024) reduction(|| : bad)
  for (int64_t i = 0; i < static_cast<int64_t>(sample.size()); ++i) {
    feat(sample[i], &data[i * dim]);
    bad = bad || !all_finite(&data[i * dim], dim);
  }
  if (bad) throw std::runtime_error("non-finite feature in k-means sample");
  const KMeansResult fit = kmeans_fit(data, dim, k, d, seed);

  std::vector<uint16_t> buckets;
  if (sample.size() == n) {
    buckets = fit.assignment;
  } else {
    buckets.resize(n);
    const std::vector<float> centroid_cdfs =
        d == Distance::EMD ? precompute_centroid_cdfs(fit) : std::vector<float>{};
#pragma omp parallel for schedule(dynamic, 4096) reduction(|| : bad)
    for (int64_t i = 0; i < static_cast<int64_t>(n); ++i) {
      float f[kHistBins];
      feat(static_cast<uint64_t>(i), f);
      bad = bad || !all_finite(f, dim);
      buckets[i] = d == Distance::EMD ? nearest_emd_cdf(centroid_cdfs, k, dim, f)
                                      : nearest(fit, f, d);
    }
    if (bad) throw std::runtime_error("non-finite feature during assignment");
  }
  std::vector<uint64_t> count(k, 0);
  for (uint16_t b : buckets) ++count[b];
  for (int c = 0; c < k; ++c)
    if (count[c] == 0) throw std::runtime_error("bucket " + std::to_string(c) + " is empty");
  return buckets;
}

void write_u16_atomic(const fs::path& p, const std::vector<uint16_t>& v) {
  const fs::path tmp = p.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 2));
    if (!f) throw std::runtime_error("failed to write " + tmp.string());
  }
  fs::rename(tmp, p);
}

void begin_build(const fs::path& dir) {
  fs::create_directories(dir);
  fs::remove(dir / "meta.json");
}

void build_abstraction(const AbstractionConfig& cfg, std::ostream& log) {
  if (cfg.k[0] != 169) throw std::invalid_argument("preflop k must be 169");
  for (int s = 1; s <= 3; ++s)
    if (cfg.k[s] < 2 || cfg.k[s] > 65535) throw std::invalid_argument("k must be in [2, 65535]");
  begin_build(cfg.out_dir);
  omp_set_num_threads(cfg.threads);
  HandIndexer ix;
  std::mt19937_64 rng(cfg.seed);
  auto t0 = std::chrono::steady_clock::now();
  auto step = [&](const std::string& what) {
    const auto now = std::chrono::steady_clock::now();
    log << "[" << std::chrono::duration<double>(now - t0).count() << " s] " << what << std::endl;
  };

  const fs::path table_path = cfg.out_dir / "river_ehs.u16";
  RiverEhsTable table = fs::exists(table_path) ? RiverEhsTable::load(table_path, ix)
                                               : RiverEhsTable::build(ix, cfg.threads);
  if (!fs::exists(table_path)) table.save(table_path);
  step("river EHS table ready");
  const RiverEhsFn ehs = table.as_fn();

  auto flop = cluster_street(ix.size(1), kHistBins, cfg.k[1], Distance::EMD,
      [&](uint64_t i, float* out) {
        Card h[2], b[5];
        ix.unindex(1, i, h, b);
        const Histogram hist = flop_histogram(h, b, ehs);
        std::copy(hist.begin(), hist.end(), out);
      }, rng, cfg.seed + 1);
  write_u16_atomic(cfg.out_dir / kBucketFile[1], flop);
  log_sizes(log, "flop", flop, cfg.k[1]);
  step("flop buckets written");

  auto turn = cluster_street(ix.size(2), kHistBins, cfg.k[2], Distance::EMD,
      [&](uint64_t i, float* out) {
        Card h[2], b[5];
        ix.unindex(2, i, h, b);
        const Histogram hist = turn_histogram(h, b, ehs);
        std::copy(hist.begin(), hist.end(), out);
      }, rng, cfg.seed + 2);
  write_u16_atomic(cfg.out_dir / kBucketFile[2], turn);
  log_sizes(log, "turn", turn, cfg.k[2]);
  step("turn buckets written");

  auto river = cluster_street(ix.size(3), kNumOpponentClusters, cfg.k[3], Distance::L2,
      [&](uint64_t i, float* out) {
        Card h[2], b[5];
        ix.unindex(3, i, h, b);
        const auto ochs = river_ochs(h, b);
        std::copy(ochs.begin(), ochs.end(), out);
      }, rng, cfg.seed + 3);
  write_u16_atomic(cfg.out_dir / kBucketFile[3], river);
  log_sizes(log, "river", river, cfg.k[3]);
  step("river buckets written");

  // meta.json is written last and atomically: its presence marks a complete build.
  const fs::path meta_tmp = cfg.out_dir / "meta.json.tmp";
  {
    std::ofstream meta(meta_tmp);
    const std::time_t now = std::time(nullptr);
    char created[32];
    std::strftime(created, sizeof created, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    meta << "{\"name\": \"" << cfg.name << "\", \"k\": [" << cfg.k[0] << ", " << cfg.k[1] << ", "
         << cfg.k[2] << ", " << cfg.k[3] << "], \"version\": 1, \"seed\": " << cfg.seed
         << ", \"created\": \"" << created << "\"}\n";
    if (!meta) throw std::runtime_error("failed to write meta.json");
  }
  fs::rename(meta_tmp, cfg.out_dir / "meta.json");
  step("meta.json written");
}

CardAbstraction CardAbstraction::load(const fs::path& dir) {
  if (!fs::is_directory(dir)) throw std::runtime_error(dir.string() + ": not a directory");
  CardAbstraction ca;
  ca.k_ = read_meta_k(dir);
  if (ca.k_[0] != 169) throw std::runtime_error("meta.json: preflop k must be 169");
  for (int s = 1; s <= 3; ++s) {
    ca.buckets_[s] = read_u16(dir / kBucketFile[s], ca.ix_.size(s));
    const uint16_t max_id = *std::max_element(ca.buckets_[s].begin(), ca.buckets_[s].end());
    if (max_id + 1 != ca.k_[s])
      throw std::runtime_error(std::string(kBucketFile[s]) + ": bucket ids do not match meta k");
  }
  for (int a = 0; a < kNumCards; ++a)
    for (int b = 0; b < kNumCards; ++b) {
      if (a == b) continue;
      const Card h[2] = {static_cast<Card>(a), static_cast<Card>(b)};
      ca.preflop_lut_[a * 52 + b] = static_cast<uint8_t>(ca.ix_.index(0, h, nullptr));
    }
  return ca;
}

uint16_t CardAbstraction::bucket(int street, const Card hole[2], const Card* board) const {
  if (street == 0) {
    if (hole[0] >= kNumCards || hole[1] >= kNumCards || hole[0] == hole[1])
      throw std::invalid_argument("invalid or duplicate card");
    return preflop_lut_[hole[0] * 52 + hole[1]];
  }
  const uint64_t i = ix_.index(street, hole, board);
  return buckets_[street][i];
}

}  // namespace pk
