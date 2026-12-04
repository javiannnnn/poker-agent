#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "abstraction/card_abstraction.h"
#include "cfr/dealer.h"
#include "fake_abstraction.h"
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
  EXPECT_EQ(a.hi_sums(), b.hi_sums());
  EXPECT_EQ(a.lo_sums(), b.lo_sums());
  EXPECT_EQ(a.hi_regrets(), b.hi_regrets());
  EXPECT_EQ(a.lo_regrets(), b.lo_regrets());
}

TEST(MccfrKuhn, RegretMatchingUniformWhenNoPositiveRegret) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  const size_t i = tr.infoset_index(0, 1);
  tr.set_regret_chips(i, -1.0);
  tr.set_regret_chips(i + 1, -2.0);
  EXPECT_EQ(tr.current_strategy(0, 1), (std::vector<float>{0.5f, 0.5f}));
}

TEST(MccfrKuhn, RegretMatchingTreatsNonPositiveAsZero) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  const size_t i = tr.infoset_index(0, 2);
  tr.set_regret_chips(i, -5.0);
  tr.set_regret_chips(i + 1, 3.0);
  EXPECT_EQ(tr.current_strategy(0, 2), (std::vector<float>{0.0f, 1.0f}));
  EXPECT_EQ(tr.count_nonfinite(), 0u);
}

TEST(MccfrKuhn, LayoutAndMemory) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, kuhn_config(1));
  // 4 decision nodes x 3 buckets x 2 actions (all street 0 -> int64 regrets + uint64 sums).
  EXPECT_EQ(tr.num_infoset_actions(), 24u);
  EXPECT_EQ(tr.hi_count(), 24u);
  EXPECT_EQ(tr.lo_count(), 0u);
  EXPECT_EQ(tr.memory_bytes(), 24u * (sizeof(int64_t) + sizeof(uint64_t)));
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
  for (size_t i = 0; i < tr.num_infoset_actions(); ++i) tr.set_strategy_sum(i, 1e9);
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
  EXPECT_EQ(tr.memory_bytes(), full - tr.hi_count() * sizeof(int64_t) - tr.lo_count() * sizeof(int32_t));
  EXPECT_EQ(tr.average_strategy(4, 2), avg);
}

namespace {
// Root (node 0, P0) has two non-terminal children, so its actions can be pruned.
MccfrConfig prune_config(double prob) {
  MccfrConfig c = kuhn_config(1);
  c.discount_every = 0;
  c.prune_after = 0;
  c.prune_threshold = -1e5f;
  c.prune_prob = prob;
  return c;
}
}  // namespace

TEST(MccfrKuhn, PrunedActionIsNotTraversedOrUpdated) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, prune_config(1.0));
  const size_t i = tr.infoset_index(0, 0);
  tr.set_regret_chips(i, 10.0);
  tr.set_regret_chips(i + 1, -1e6);
  tr.run(2000);
  EXPECT_EQ(tr.get_regret_chips(i + 1), -1e6);
}

TEST(MccfrKuhn, NoPruningWhenProbabilityZero) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, prune_config(0.0));
  const size_t i = tr.infoset_index(0, 0);
  tr.set_regret_chips(i, 10.0);
  tr.set_regret_chips(i + 1, -1e6);
  tr.run(2000);
  EXPECT_NE(tr.get_regret_chips(i + 1), -1e6);
}

TEST(MccfrKuhn, NeverPrunesAnActionWithPositiveProbability) {
  // All regrets negative: regret matching plays uniformly, so nothing may be pruned.
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, prune_config(1.0));
  const size_t i = tr.infoset_index(0, 0);
  tr.set_regret_chips(i, -2e6);
  tr.set_regret_chips(i + 1, -1e6);
  tr.run(200);
  EXPECT_NE(tr.get_regret_chips(i), -2e6);
  EXPECT_NE(tr.get_regret_chips(i + 1), -1e6);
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
    for (size_t i = 0; i < tr.num_infoset_actions(); ++i) s += tr.get_strategy_sum(i);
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

TEST(MccfrKuhn, DcfrConvergesSingleAndMultiThreaded) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  for (int threads : {1, 4}) {
    MccfrConfig c = kuhn_config(threads);
    c.dcfr_alpha = 1.5;
    c.dcfr_beta = 0.5;
    c.dcfr_gamma = 2.0;
    MccfrTrainer tr(t, d, c);
    tr.run(200000);
    EXPECT_LT(kuhn::exploitability(t, tr), 0.01) << "threads=" << threads;
    EXPECT_NEAR(kuhn::value_p0(t, tr), -1.0 / 18.0, 0.01) << "threads=" << threads;
  }
}

TEST(MccfrKuhn, PrunedNegativeRegretsStayFrozenThroughDcfr) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrConfig c = kuhn_config(1);
  c.discount_every = 100;
  c.discount_until = 1000;
  c.prune_after = 0;
  c.prune_threshold = -1e5f;
  c.prune_prob = 1.0;
  MccfrTrainer tr(t, d, c);
  const size_t i = tr.infoset_index(0, 0);
  tr.set_regret_chips(i, 10.0);
  tr.set_regret_chips(i + 1, -1e6);
  tr.run(200);
  EXPECT_EQ(tr.get_regret_chips(i + 1), -1e6);
}

TEST(MccfrKuhn, PairedMtTraversalRunsCleanlyOnHunl) {
  const auto abs_dir = test_support::fake_abstraction("pk_fake_abs_mt_paired", {169, 2, 2, 2});
  CardAbstraction ca = CardAbstraction::load(abs_dir);
  HunlDealer dealer = HunlDealer::from_abstraction(ca);
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  MccfrConfig c;
  c.seed = 7;
  c.threads = 4;
  c.discount_every = 5000;
  c.discount_until = 20000;
  c.prune_after = 2000;
  c.prune_threshold = -1000.0f;
  c.strategy_every = 8;
  MccfrTrainer tr(tree, dealer, c);
  tr.run(20000);
  EXPECT_EQ(tr.iteration(), 20000u);
  EXPECT_EQ(tr.count_nonfinite(), 0u);
  double total_sum = 0.0;
  for (size_t i = 0; i < tr.num_infoset_actions(); ++i) total_sum += tr.get_strategy_sum(i);
  EXPECT_GT(total_sum, 0.0);
}

TEST(MccfrKuhn, PreflopBufferEnabledForLargeLean) {
  const auto abs_dir = test_support::fake_abstraction("pk_fake_abs_prebuf_ll", {169, 2, 2, 2});
  CardAbstraction ca = CardAbstraction::load(abs_dir);
  HunlDealer dealer = HunlDealer::from_abstraction(ca);
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("large_lean"));
  MccfrConfig c;
  c.threads = 2;
  MccfrTrainer tr(tree, dealer, c);
  EXPECT_TRUE(tr.using_preflop_buffer());
}

TEST(MccfrKuhn, OnTheFlyLinearStrategyWeightConverges) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrConfig c = kuhn_config(2);
  c.strategy_weight_gamma = 1.0;
  c.strategy_weight_period = 10000;
  c.strategy_every = 4;
  MccfrTrainer tr(t, d, c);
  tr.run(200000);
  EXPECT_LT(kuhn::exploitability(t, tr), 0.015);
  EXPECT_NEAR(kuhn::value_p0(t, tr), -1.0 / 18.0, 0.015);
}

TEST(MccfrKuhn, PerStreetPruneThresholds) {
  const auto abs_dir = test_support::fake_abstraction("pk_fake_abs_per_street_prune", {169, 2, 2, 2});
  CardAbstraction ca = CardAbstraction::load(abs_dir);
  HunlDealer dealer = HunlDealer::from_abstraction(ca);
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  MccfrConfig c;
  c.threads = 2;
  c.discount_every = 1000;
  c.discount_until = 5000;
  c.prune_after = 500;
  c.prune_thresholds = {-1e7f, -2e6f, -5e5f, -2e5f};
  MccfrTrainer tr(tree, dealer, c);
  EXPECT_TRUE(tr.will_discount_in(1000));
  EXPECT_FALSE(tr.will_discount_in(500));
  tr.run(4000);
  EXPECT_EQ(tr.discounts(), 4u);
  EXPECT_EQ(tr.count_nonfinite(), 0u);
}

TEST(MccfrKuhn, FourPassDuplicateDealHunl) {
  const auto abs_dir = test_support::fake_abstraction("pk_fake_abs_4pass", {169, 2, 2, 2});
  CardAbstraction ca = CardAbstraction::load(abs_dir);
  HunlDealer dealer = HunlDealer::from_abstraction(ca);
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  MccfrConfig c;
  c.seed = 11;
  c.threads = 1;
  c.strategy_weight_gamma = 1.0;
  c.strategy_weight_period = 1000;
  MccfrTrainer tr(tree, dealer, c);
  tr.run(4096);
  EXPECT_EQ(tr.iteration(), 4096u);
  EXPECT_EQ(tr.count_nonfinite(), 0u);
}

TEST(MccfrKuhn, ProgressiveDiscountAndPotScaledPruningWork) {
  const auto abs_dir = test_support::fake_abstraction("pk_fake_abs_pot_prune", {169, 2, 2, 2});
  CardAbstraction ca = CardAbstraction::load(abs_dir);
  HunlDealer dealer = HunlDealer::from_abstraction(ca);
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  MccfrConfig c;
  c.threads = 2;
  c.discount_every = 100;
  c.discount_until = UINT64_MAX;
  c.discount_progressive = true;
  c.strategy_weight_gamma = 2.0;
  c.strategy_weight_period = 1000;
  c.prune_after = 500;
  c.prune_pot_scales = {500.0f, 200.0f, 100.0f, 0.0f};  // river pruning disabled (0.0)
  MccfrTrainer tr(tree, dealer, c);
  tr.run(3000);
  // 0..2000 at step 100 (20 discounts) + 2000..3000 at step 500 (2 discounts) = 22 discounts.
  EXPECT_EQ(tr.discounts(), 22u);
  EXPECT_EQ(tr.count_nonfinite(), 0u);
}

TEST(MccfrKuhn, PotScaledDiscountProtectsPrunedSmallPotWhileDiscountingUnprunedBigPot) {
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  // Dealer that always deals bucket 0 so bucket 1 is untouched by traversal, isolating discount().
  struct Bucket0Dealer : Dealer {
    int num_buckets(int s) const override { return s == 0 ? 3 : 2; }
    Deal deal(std::mt19937_64&) const override {
      Deal d{};
      d.showdown = 1;
      return d;
    }
  } dealer;

  uint32_t small_pot_node = UINT32_MAX;
  uint32_t big_pot_node = UINT32_MAX;
  int64_t small_pot_val = INT64_MAX;
  int64_t big_pot_val = 0;
  for (uint32_t nd = 0; nd < tree.num_nodes(); ++nd) {
    const Node& n = tree.node(nd);
    if (n.player == -1 || n.street != 1) continue;
    const int64_t pot = static_cast<int64_t>(n.contrib[0]) + n.contrib[1];
    if (pot < small_pot_val) {
      small_pot_val = pot;
      small_pot_node = nd;
    }
    if (pot > big_pot_val) {
      big_pot_val = pot;
      big_pot_node = nd;
    }
  }
  ASSERT_NE(small_pot_node, UINT32_MAX);
  ASSERT_NE(big_pot_node, UINT32_MAX);
  ASSERT_GT(big_pot_val, small_pot_val * 4);

  for (int threads : {1, 2}) {
    MccfrConfig c;
    c.threads = threads;
    c.discount_every = 10;
    c.discount_until = 100;
    c.prune_after = 0;
    c.prune_prob = 0.0;
    c.prune_pot_scales = {100.0f, 100.0f, 100.0f, 100.0f};
    MccfrTrainer tr(tree, dealer, c);

    // Threshold = -100 * pot chips.
    // Small pot: choose midway between small_pot_val and big_pot_val so small is < thresh (frozen)
    // and big is > thresh (discounted).
    const double test_reg = -100.0 * static_cast<double>(small_pot_val) * 2.0;
    const size_t s_idx = tr.infoset_index(small_pot_node, 1);
    const size_t b_idx = tr.infoset_index(big_pot_node, 1);
    tr.set_regret_chips(s_idx, test_reg);
    tr.set_regret_chips(b_idx, test_reg);
    tr.run(10);
    EXPECT_EQ(tr.discounts(), 1u);
    EXPECT_EQ(tr.get_regret_chips(s_idx), test_reg) << "threads=" << threads;
    EXPECT_GT(tr.get_regret_chips(b_idx), test_reg) << "threads=" << threads;
  }
}

TEST(MccfrKuhn, DcfrBetaZeroVsHalfConvergence) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  for (double beta : {0.5, 0.0}) {
    MccfrConfig c = kuhn_config(1);
    c.dcfr_alpha = 1.5;
    c.dcfr_beta = beta;
    c.dcfr_gamma = 2.0;
    MccfrTrainer tr(t, d, c);
    tr.run(200000);
    const double expl = kuhn::exploitability(t, tr);
    std::cout << "[kuhn dcfr beta=" << beta << "] exploitability=" << expl << "\n";
    EXPECT_LT(expl, 0.01);
  }
}
