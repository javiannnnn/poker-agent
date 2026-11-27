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
  EXPECT_EQ(a.strategy_sums(), b.strategy_sums());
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
