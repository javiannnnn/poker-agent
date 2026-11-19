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
  // Regret-based pruning (Brown & Sandholm): from iteration prune_after, a fraction prune_prob
  // of iterations skip the traverser's actions whose regret is below prune_threshold and that
  // regret matching plays with probability 0. Terminal children are never skipped.
  uint64_t prune_after = UINT64_MAX;  // never
  float prune_threshold = -3e8f;
  double prune_prob = 0.95;
  // Average-strategy updates happen on a random 1/strategy_every of iterations, weighted by
  // strategy_every (unbiased; fewer contended writes). 1 = every iteration.
  uint32_t strategy_every = 1;
};

// External-sampling MCCFR with linear discounting. Info set = (node, bucket of the
// acting seat at the node's street). The tree and dealer must outlive the trainer.
class MccfrTrainer {
 public:
  MccfrTrainer(const BettingTree& tree, const Dealer& dealer, MccfrConfig cfg);

  void run(uint64_t iterations);

  uint64_t iteration() const { return iteration_; }
  uint64_t discounts() const { return discounts_; }
  size_t num_infoset_actions() const { return strategy_sums_.size(); }
  size_t memory_bytes() const {
    return regrets_.size() * sizeof(float) + strategy_sums_.size() * sizeof(double);
  }
  size_t infoset_index(uint32_t node, uint16_t bucket) const;

  std::vector<float> current_strategy(uint32_t node, uint16_t bucket) const;
  std::vector<float> average_strategy(uint32_t node, uint16_t bucket) const;
  size_t count_nonfinite() const;
  // Frees the regret table (read-only use, e.g. a playing policy). run() then throws.
  void release_regrets();

  // Raw state for checkpoints.
  std::vector<float>& regrets() { return regrets_; }
  std::vector<double>& strategy_sums() { return strategy_sums_; }
  const std::vector<float>& regrets() const { return regrets_; }
  const std::vector<double>& strategy_sums() const { return strategy_sums_; }
  std::vector<std::string> rng_states() const;
  void restore(uint64_t iteration, uint64_t discounts, const std::vector<std::string>& rng_states);
  const MccfrConfig& config() const { return cfg_; }

 private:
  struct Pass {
    int traverser;
    bool prune;
    double strategy_weight;  // 0 = no average-strategy update this iteration
  };
  double traverse(uint32_t n, const Pass& pass, const Deal& deal, std::mt19937_64& rng);
  void regret_matching(size_t base, int num_actions, double* out) const;
  void run_chunk(uint64_t count);
  void discount();
  float load_regret(size_t i) const;
  template <typename T>
  void add(std::vector<T>& v, size_t i, T delta);

  const BettingTree& tree_;
  const Dealer& dealer_;
  MccfrConfig cfg_;
  std::vector<size_t> offset_;  // per node; only meaningful for decision nodes
  std::vector<float> regrets_;
  // double: float sums stop absorbing small probabilities once they pass ~1e5-1e7.
  std::vector<double> strategy_sums_;
  std::vector<std::mt19937_64> rngs_;  // one per thread
  uint64_t iteration_ = 0, discounts_ = 0;
};

}  // namespace pk
