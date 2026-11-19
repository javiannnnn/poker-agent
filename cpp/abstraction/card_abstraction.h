#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <ostream>
#include <string>
#include <vector>

#include "abstraction/indexer.h"

namespace pk {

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

 private:
  CardAbstraction() = default;
  HandIndexer ix_;
  std::array<int, 4> k_{};
  std::array<std::vector<uint16_t>, 4> buckets_;  // [0] unused
};

}  // namespace pk
