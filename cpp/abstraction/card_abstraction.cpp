#include "abstraction/card_abstraction.h"

#include <omp.h>

#include <algorithm>
#include <chrono>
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
constexpr uint64_t kMaxSample = 2'000'000;

std::vector<uint64_t> sample_indices(uint64_t n, std::mt19937_64& rng) {
  std::vector<uint64_t> idx;
  if (n <= kMaxSample) {
    idx.resize(n);
    for (uint64_t i = 0; i < n; ++i) idx[i] = i;
    return idx;
  }
  std::uniform_int_distribution<uint64_t> pick(0, n - 1);
  idx.resize(kMaxSample);
  for (auto& i : idx) i = pick(rng);
  std::sort(idx.begin(), idx.end());
  idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
  return idx;
}

// Feature vector for one index of a street, written to out[0..dim).
using FeatureFn = std::function<void(uint64_t index, float* out)>;

std::vector<uint16_t> cluster_street(uint64_t n, int dim, int k, Distance d, const FeatureFn& feat,
                                     std::mt19937_64& rng, uint64_t seed) {
  if (dim > kHistBins) throw std::invalid_argument("feature dim exceeds streaming buffer");
  const auto sample = sample_indices(n, rng);
  std::vector<float> data(sample.size() * dim);
#pragma omp parallel for schedule(dynamic, 1024)
  for (int64_t i = 0; i < static_cast<int64_t>(sample.size()); ++i) feat(sample[i], &data[i * dim]);
  const KMeansResult fit = kmeans_fit(data, dim, k, d, seed);
  if (sample.size() == n) return fit.assignment;

  std::vector<uint16_t> buckets(n);
#pragma omp parallel for schedule(dynamic, 4096)
  for (int64_t i = 0; i < static_cast<int64_t>(n); ++i) {
    float f[kHistBins];
    feat(static_cast<uint64_t>(i), f);
    buckets[i] = nearest(fit, f, d);
  }
  return buckets;
}

void write_u16(const fs::path& p, const std::vector<uint16_t>& v) {
  std::ofstream f(p, std::ios::binary);
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 2));
  if (!f) throw std::runtime_error("failed to write " + p.string());
}

std::vector<uint16_t> read_u16(const fs::path& p, uint64_t n) {
  if (!fs::exists(p) || fs::file_size(p) != n * 2)
    throw std::runtime_error(p.string() + ": missing or wrong size");
  std::vector<uint16_t> v(n);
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

void build_abstraction(const AbstractionConfig& cfg, std::ostream& log) {
  if (cfg.k[0] != 169) throw std::invalid_argument("preflop k must be 169");
  fs::create_directories(cfg.out_dir);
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
  write_u16(cfg.out_dir / kBucketFile[1], flop);
  log_sizes(log, "flop", flop, cfg.k[1]);
  step("flop buckets written");

  auto turn = cluster_street(ix.size(2), kHistBins, cfg.k[2], Distance::EMD,
      [&](uint64_t i, float* out) {
        Card h[2], b[5];
        ix.unindex(2, i, h, b);
        const Histogram hist = turn_histogram(h, b, ehs);
        std::copy(hist.begin(), hist.end(), out);
      }, rng, cfg.seed + 2);
  write_u16(cfg.out_dir / kBucketFile[2], turn);
  log_sizes(log, "turn", turn, cfg.k[2]);
  step("turn buckets written");

  auto river = cluster_street(ix.size(3), kNumOpponentClusters, cfg.k[3], Distance::L2,
      [&](uint64_t i, float* out) {
        Card h[2], b[5];
        ix.unindex(3, i, h, b);
        const auto ochs = river_ochs(h, b);
        std::copy(ochs.begin(), ochs.end(), out);
      }, rng, cfg.seed + 3);
  write_u16(cfg.out_dir / kBucketFile[3], river);
  log_sizes(log, "river", river, cfg.k[3]);
  step("river buckets written");

  std::ofstream meta(cfg.out_dir / "meta.json");
  const std::time_t now = std::time(nullptr);
  char created[32];
  std::strftime(created, sizeof created, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
  meta << "{\"name\": \"" << cfg.name << "\", \"k\": [" << cfg.k[0] << ", " << cfg.k[1] << ", "
       << cfg.k[2] << ", " << cfg.k[3] << "], \"version\": 1, \"seed\": " << cfg.seed
       << ", \"created\": \"" << created << "\"}\n";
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
    if (max_id >= ca.k_[s])
      throw std::runtime_error(std::string(kBucketFile[s]) + ": bucket id exceeds meta k");
  }
  return ca;
}

uint16_t CardAbstraction::bucket(int street, const Card hole[2], const Card* board) const {
  const uint64_t i = ix_.index(street, hole, board);
  return street == 0 ? static_cast<uint16_t>(i) : buckets_[street][i];
}

}  // namespace pk
