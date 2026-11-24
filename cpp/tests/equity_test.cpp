#include "engine/equity.h"

#include <gtest/gtest.h>

#include <random>
#include <stdexcept>

#include "engine/eval.h"

using namespace pk;

TEST(Equity, PocketAcesPreflop) {
  auto aa = parse_cards("AsAh");
  EXPECT_NEAR(equity_vs_random(aa.data(), {}, 200000, 1), 0.852, 0.01);
}

TEST(Equity, SevenDeuceOffsuitPreflop) {
  auto hand = parse_cards("7c2d");
  EXPECT_NEAR(equity_vs_random(hand.data(), {}, 200000, 1), 0.346, 0.01);
}

TEST(Equity, NutsOnRiverAlwaysWins) {
  auto hole = parse_cards("AsKs");
  auto board = parse_cards("QsJsTs2c3d");
  EXPECT_DOUBLE_EQ(equity_vs_random(hole.data(), board, 1000, 7), 1.0);
}

TEST(Equity, FixedSeedIsDeterministic) {
  auto hole = parse_cards("9h9d");
  auto board = parse_cards("2c7h");
  EXPECT_EQ(equity_vs_random(hole.data(), board, 5000, 42),
            equity_vs_random(hole.data(), board, 5000, 42));
}

TEST(Equity, CombosAreLexicographicPairs) {
  ASSERT_EQ(combos().size(), static_cast<size_t>(kNumCombos));
  EXPECT_EQ(combos()[0].c[0], 0);
  EXPECT_EQ(combos()[0].c[1], 1);
  EXPECT_EQ(combos()[51].c[0], 1);
  EXPECT_EQ(combos()[51].c[1], 2);
  EXPECT_EQ(combos().back().c[0], 50);
  EXPECT_EQ(combos().back().c[1], 51);
}

TEST(Equity, RangeOnRiverMatchesBruteForce) {
  auto hole = parse_cards("9h9d");
  auto board = parse_cards("2c7h9s9cKd");  // quads: beats everything but nothing ties it
  std::vector<double> uniform(kNumCombos, 1.0);
  EXPECT_DOUBLE_EQ(equity_vs_range(hole.data(), board, uniform), 1.0);

  auto weak = parse_cards("3c4d");
  auto board2 = parse_cards("AsKsQh8d6c");
  std::vector<double> w(kNumCombos, 0.0);
  double score = 0, total = 0;
  std::mt19937_64 rng(3);
  Card me[7] = {board2[0], board2[1], board2[2], board2[3], board2[4], weak[0], weak[1]};
  const HandRank mine = eval7(me);
  for (int i = 0; i < kNumCombos; ++i) {
    const Combo& k = combos()[i];
    w[i] = std::uniform_real_distribution<double>(0, 1)(rng);
    CardMask m = card_bit(weak[0]) | card_bit(weak[1]);
    for (Card c : board2) m |= card_bit(c);
    if (m & (card_bit(k.c[0]) | card_bit(k.c[1]))) continue;
    Card opp[7] = {board2[0], board2[1], board2[2], board2[3], board2[4], k.c[0], k.c[1]};
    const HandRank v = eval7(opp);
    score += w[i] * (mine > v ? 1.0 : mine == v ? 0.5 : 0.0);
    total += w[i];
  }
  EXPECT_NEAR(equity_vs_range(weak.data(), board2, w), score / total, 1e-12);
}

TEST(Equity, UniformRangeOnFlopMatchesRandomOpponent) {
  auto hole = parse_cards("AhQh");
  auto board = parse_cards("Jh7h2c");
  std::vector<double> uniform(kNumCombos, 1.0);
  EXPECT_NEAR(equity_vs_range(hole.data(), board, uniform),
              equity_vs_random(hole.data(), board, 400000, 9), 0.005);
}

TEST(Equity, RangeIsConditionedOnWeights) {
  auto hole = parse_cards("KcKd");
  auto board = parse_cards("2s7h9dJc");
  std::vector<double> aces(kNumCombos, 0.0), threes(kNumCombos, 0.0);
  for (int i = 0; i < kNumCombos; ++i) {
    const Combo& k = combos()[i];
    if (rank(k.c[0]) == 12 && rank(k.c[1]) == 12) aces[i] = 1;
    if (rank(k.c[0]) == 1 && rank(k.c[1]) == 1) threes[i] = 1;
  }
  EXPECT_NEAR(equity_vs_range(hole.data(), board, aces), 2.0 / 44, 1e-12);  // a K on the river
  EXPECT_NEAR(equity_vs_range(hole.data(), board, threes), 1.0 - 2.0 / 44, 1e-12);
  std::vector<double> none(kNumCombos, 0.0);
  EXPECT_THROW(equity_vs_range(hole.data(), board, none), std::invalid_argument);
}
