#pragma once

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "cfr/betting.h"
#include "cfr/dealer.h"

namespace pk {

struct MccfrConfig {
  uint64_t seed = 1;
  int threads = 1;
  uint64_t discount_every = 1'000'000;  // 0 disables linear discounting
  uint64_t discount_until = 50'000'000;
};

// External-sampling MCCFR with linear discounting. Info set = (node, bucket of the
// acting seat at the node's street). The tree and dealer must outlive the trainer.
class MccfrTrainer {
 public:
  MccfrTrainer(const BettingTree& tree, const Dealer& dealer, MccfrConfig cfg);

  void run(uint64_t iterations);

  uint64_t iteration() const { return iteration_; }
  uint64_t discounts() const { return discounts_; }
  size_t num_infoset_actions() const { return regrets_.size(); }
  size_t memory_bytes() const { return (regrets_.size() + strategy_sums_.size()) * sizeof(float); }
  size_t infoset_index(uint32_t node, uint16_t bucket) const;

  std::vector<float> current_strategy(uint32_t node, uint16_t bucket) const;
  std::vector<float> average_strategy(uint32_t node, uint16_t bucket) const;
  size_t count_nonfinite() const;

  // Raw state for checkpoints.
  std::vector<float>& regrets() { return regrets_; }
  std::vector<float>& strategy_sums() { return strategy_sums_; }
  const std::vector<float>& regrets() const { return regrets_; }
  const std::vector<float>& strategy_sums() const { return strategy_sums_; }
  std::vector<std::string> rng_states() const;
  void restore(uint64_t iteration, uint64_t discounts, const std::vector<std::string>& rng_states);
  const MccfrConfig& config() const { return cfg_; }

 private:
  double traverse(uint32_t n, int traverser, const Deal& deal, std::mt19937_64& rng);
  void regret_matching(size_t base, int num_actions, double* out) const;
  void run_chunk(uint64_t count);
  void discount();
  float load(const std::vector<float>& v, size_t i) const;
  void add(std::vector<float>& v, size_t i, float delta);

  const BettingTree& tree_;
  const Dealer& dealer_;
  MccfrConfig cfg_;
  std::vector<size_t> offset_;  // per node; only meaningful for decision nodes
  std::vector<float> regrets_, strategy_sums_;
  std::vector<std::mt19937_64> rngs_;  // one per thread
  uint64_t iteration_ = 0, discounts_ = 0;
};

}  // namespace pk
