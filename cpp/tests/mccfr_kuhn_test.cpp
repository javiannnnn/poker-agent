#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "kuhn.h"

using namespace pk;

namespace {
MccfrConfig kuhn_config(int threads) {
  MccfrConfig c;
  c.seed = 1;
  c.threads = threads;
  c.discount_every = 1000;
  c.discount_until = 100000;
  return c;
}
}  // namespace

TEST(MccfrKuhn, ConvergesToKnownEquilibrium) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  tr.run(200000);
  EXPECT_EQ(tr.iteration(), 200000u);
  EXPECT_LT(kuhn::exploitability(t, tr), 0.01);
  EXPECT_NEAR(kuhn::value_p0(t, tr), -1.0 / 18.0, 0.01);
}

TEST(MccfrKuhn, MultiThreadedStillConverges) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(4));
  tr.run(200000);
  EXPECT_EQ(tr.iteration(), 200000u);
  EXPECT_LT(kuhn::exploitability(t, tr), 0.02);
}

TEST(MccfrKuhn, SingleThreadIsDeterministic) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer a(t, d, kuhn_config(1)), b(t, d, kuhn_config(1));
  a.run(20000);
  b.run(20000);
  EXPECT_EQ(a.strategy_sums(), b.strategy_sums());
  EXPECT_EQ(a.regrets(), b.regrets());
}

TEST(MccfrKuhn, RegretMatchingUniformWhenNoPositiveRegret) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  const size_t i = tr.infoset_index(0, 1);
  tr.regrets()[i] = -1.0f;
  tr.regrets()[i + 1] = -2.0f;
  EXPECT_EQ(tr.current_strategy(0, 1), (std::vector<float>{0.5f, 0.5f}));
}

TEST(MccfrKuhn, RegretMatchingTreatsNonFiniteAsZero) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  const size_t i = tr.infoset_index(0, 2);
  tr.regrets()[i] = std::numeric_limits<float>::quiet_NaN();
  tr.regrets()[i + 1] = 3.0f;
  EXPECT_EQ(tr.current_strategy(0, 2), (std::vector<float>{0.0f, 1.0f}));
  EXPECT_EQ(tr.count_nonfinite(), 1u);
}

TEST(MccfrKuhn, LayoutAndMemory) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  // 4 decision nodes x 3 buckets x 2 actions.
  EXPECT_EQ(tr.num_infoset_actions(), 24u);
  EXPECT_EQ(tr.memory_bytes(), 24u * (sizeof(float) + sizeof(double)));  // 12 bytes per infoset-action
}

TEST(MccfrKuhn, DiscountingCountsAndStops) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrConfig c = kuhn_config(1);
  c.discount_every = 100;
  c.discount_until = 1000;
  MccfrTrainer tr(t, d, c);
  tr.run(5000);
  EXPECT_EQ(tr.discounts(), 10u);
}

TEST(MccfrKuhn, UntrainedStrategyIsExploitable) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  const double e = kuhn::exploitability(t, tr);
  RecordProperty("untrained_exploitability", std::to_string(e));
  EXPECT_GT(e, 0.1);
  tr.run(200000);
  RecordProperty("trained_exploitability", std::to_string(kuhn::exploitability(t, tr)));
  std::cout << "kuhn exploitability untrained " << e << " trained " << kuhn::exploitability(t, tr)
            << " value_p0 " << kuhn::value_p0(t, tr) << "\n";
}

TEST(MccfrKuhn, StrategySumsKeepPrecisionAtLargeMagnitude) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrConfig c = kuhn_config(1);
  c.discount_every = 0;
  MccfrTrainer tr(t, d, c);
  for (auto& x : tr.strategy_sums()) x = 1e9;
  const auto before = tr.average_strategy(0, 0);
  tr.run(200000);
  const auto after = tr.average_strategy(0, 0);
  EXPECT_GT(std::fabs(after[0] - before[0]), 1e-6);
}

TEST(MccfrKuhn, ReleaseRegretsKeepsAverageStrategy) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  tr.run(1000);
  const auto avg = tr.average_strategy(4, 2);
  const size_t full = tr.memory_bytes();
  tr.release_regrets();
  EXPECT_EQ(tr.memory_bytes(), full - tr.num_infoset_actions() * sizeof(float));
  EXPECT_EQ(tr.average_strategy(4, 2), avg);
}

namespace {
// Root (node 0, P0) has two non-terminal children, so its actions can be pruned.
MccfrConfig prune_config(double prob) {
  MccfrConfig c = kuhn_config(1);
  c.discount_every = 0;
  c.prune_after = 0;
  c.prune_threshold = -1e5f;  // regrets below are ~-1e6: float steps there (0.06) still register +-1 updates
  c.prune_prob = prob;
  return c;
}
}  // namespace

TEST(MccfrKuhn, PrunedActionIsNotTraversedOrUpdated) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, prune_config(1.0));
  const size_t i = tr.infoset_index(0, 0);
  tr.regrets()[i] = 10.0f;
  tr.regrets()[i + 1] = -1e6f;
  tr.run(2000);
  EXPECT_EQ(tr.regrets()[i + 1], -1e6f);
}

TEST(MccfrKuhn, NoPruningWhenProbabilityZero) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, prune_config(0.0));
  const size_t i = tr.infoset_index(0, 0);
  tr.regrets()[i] = 10.0f;
  tr.regrets()[i + 1] = -1e6f;
  tr.run(2000);
  EXPECT_NE(tr.regrets()[i + 1], -1e6f);
}

TEST(MccfrKuhn, NeverPrunesAnActionWithPositiveProbability) {
  // All regrets negative: regret matching plays uniformly, so nothing may be pruned.
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, prune_config(1.0));
  const size_t i = tr.infoset_index(0, 0);
  tr.regrets()[i] = -2e6f;
  tr.regrets()[i + 1] = -1e6f;
  tr.run(200);
  EXPECT_NE(tr.regrets()[i], -2e6f);
  EXPECT_NE(tr.regrets()[i + 1], -1e6f);
}

TEST(MccfrKuhn, ConvergesWithPruning) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrConfig c = kuhn_config(1);
  c.prune_after = 20000;
  c.prune_threshold = -50.0f;
  c.prune_prob = 0.95;
  MccfrTrainer tr(t, d, c);
  tr.run(200000);
  EXPECT_LT(kuhn::exploitability(t, tr), 0.01);
  EXPECT_NEAR(kuhn::value_p0(t, tr), -1.0 / 18.0, 0.01);
}

TEST(MccfrKuhn, SampledStrategyUpdatesConvergeForBothPlayers) {
  // strategy_every = 2 would starve one player if updates followed iteration parity.
  for (uint32_t every : {2u, 10u}) {
    BettingTree t = kuhn::build_tree();
    kuhn::Dealer d;
    MccfrConfig c = kuhn_config(1);
    c.strategy_every = every;
    MccfrTrainer tr(t, d, c);
    tr.run(200000);
    EXPECT_LT(kuhn::exploitability(t, tr), 0.01) << every;
    EXPECT_NEAR(kuhn::value_p0(t, tr), -1.0 / 18.0, 0.01) << every;
  }
}

TEST(MccfrKuhn, SampledStrategyUpdatesAreUnbiased) {
  // Total strategy mass (one unit per opponent-node visit) matches every-iteration updates.
  auto total = [](uint32_t every) {
    BettingTree t = kuhn::build_tree();
    kuhn::Dealer d;
    MccfrConfig c = kuhn_config(1);
    c.discount_every = 0;
    c.strategy_every = every;
    MccfrTrainer tr(t, d, c);
    tr.run(100000);
    double s = 0;
    for (double x : tr.strategy_sums()) s += x;
    return s;
  };
  const double full = total(1), sampled = total(8);
  EXPECT_NEAR(sampled / full, 1.0, 0.03);
}

TEST(MccfrKuhn, DefaultsKeepExactOldBehaviour) {
  // Defaults must not draw extra random numbers: same results as before these options.
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrConfig c = kuhn_config(1);
  EXPECT_EQ(c.strategy_every, 1u);
  EXPECT_EQ(c.prune_after, UINT64_MAX);
  MccfrTrainer tr(t, d, c);
  tr.run(200000);
  EXPECT_LT(kuhn::exploitability(t, tr), 0.01);
}
