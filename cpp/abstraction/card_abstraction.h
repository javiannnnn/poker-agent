#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <ostream>
#include <string>
#include <vector>

#include <functional>
#include <random>

#include "abstraction/indexer.h"
#include "abstraction/kmeans.h"

namespace pk {

// Feature vector for one index of a street, written to out[0..dim).
using FeatureFn = std::function<void(uint64_t index, float* out)>;
constexpr uint64_t kMaxKMeansSample = 2'000'000;

// Fits k-means on up to max_sample indices of [0, n) and assigns every index.
// Throws std::runtime_error on non-finite features or if any bucket ends up empty.
std::vector<uint16_t> cluster_street(uint64_t n, int dim, int k, Distance d, const FeatureFn& feat,
                                     std::mt19937_64& rng, uint64_t seed,
                                     uint64_t max_sample = kMaxKMeansSample);

// Writes to path + ".tmp" then renames, so a crash never leaves a partial file.
void write_u16_atomic(const std::filesystem::path& path, const std::vector<uint16_t>& v);

// Invalidates a previous build in `dir` (removes meta.json) before files are rewritten.
void begin_build(const std::filesystem::path& dir);

struct AbstractionConfig {
  std::string name;
  std::array<int, 4> k;  // k[0] must be 169 (lossless preflop)
  uint64_t seed = 1;
  int threads = 1;
  std::filesystem::path out_dir;
};

// Builds river EHS table (reused if present), then flop (EMD), turn (EMD) and
// river (OCHS, L2) buckets, and meta.json, into cfg.out_dir.
void build_abstraction(const AbstractionConfig& cfg, std::ostream& log);

// Read-only bucket lookup for a built abstraction directory.
class CardAbstraction {
 public:
  static CardAbstraction load(const std::filesystem::path& dir);

  int num_buckets(int street) const { return k_[street]; }
  // Street 0 returns the lossless preflop class (0..168).
  uint16_t bucket(int street, const Card hole[2], const Card* board) const;
  // Fast unchecked path for valid dealt cards (O(1) L1 LUT for preflop).
  uint16_t bucket_unchecked(int street, const Card hole[2], const Card* board) const {
    if (street == 0) return preflop_lut_[hole[0] * 52 + hole[1]];
    return buckets_[street][ix_.index_unchecked(street, hole, board)];
  }

 private:
  CardAbstraction() = default;
  HandIndexer ix_;
  std::array<int, 4> k_{};
  std::array<std::vector<uint16_t>, 4> buckets_;  // [0] unused
  std::array<uint8_t, 52 * 52> preflop_lut_{};
};

}  // namespace pk
