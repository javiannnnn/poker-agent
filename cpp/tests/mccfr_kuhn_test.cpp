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
  EXPECT_EQ(tr.memory_bytes(), 24u * 8);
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
