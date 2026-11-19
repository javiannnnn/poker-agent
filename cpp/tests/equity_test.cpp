#include "engine/equity.h"

#include <gtest/gtest.h>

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
