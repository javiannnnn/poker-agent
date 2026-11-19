#include "engine/eval.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <random>
#include <unordered_set>

#include "engine/cards.h"

using namespace pk;

namespace {
HandRank eval5s(std::string_view text) {
  auto c = parse_cards(text);
  return eval5(c.data());
}
HandRank eval7s(std::string_view text) {
  auto c = parse_cards(text);
  return eval7(c.data());
}
}  // namespace

TEST(Eval, WheelLosesToSixHighStraight) {
  EXPECT_EQ(category(eval5s("As2d3h4c5s")), Straight);
  EXPECT_LT(eval5s("As2d3h4c5s"), eval5s("2d3h4c5s6d"));
}

TEST(Eval, RoyalFlushIsStraightFlush) {
  EXPECT_EQ(category(eval5s("AsKsQsJsTs")), StraightFlush);
}

TEST(Eval, KickerBreaksPairTie) {
  EXPECT_GT(eval5s("AsAdKhQcJs"), eval5s("AhAcKdQsTs"));
}

TEST(Eval, IdenticalTwoPairAcrossSuitsTies) {
  EXPECT_EQ(eval5s("AsAdKhKc2s"), eval5s("AhAcKdKs2d"));
}

TEST(Eval, SevenCardPicksFlushOverStraight) {
  EXPECT_EQ(category(eval7s("2h3h4h5d6c9hKh")), Flush);
}

TEST(Eval, SevenCardMatchesBestFiveOfSeven) {
  std::mt19937_64 rng(12345);
  std::array<Card, 52> deck;
  for (int i = 0; i < 52; ++i) deck[i] = static_cast<Card>(i);
  for (int trial = 0; trial < 100000; ++trial) {
    for (int i = 0; i < 7; ++i) {
      std::uniform_int_distribution<int> d(i, 51);
      std::swap(deck[i], deck[d(rng)]);
    }
    HandRank best = 0;
    for (int skip1 = 0; skip1 < 7; ++skip1)
      for (int skip2 = skip1 + 1; skip2 < 7; ++skip2) {
        Card five[5];
        int n = 0;
        for (int i = 0; i < 7; ++i)
          if (i != skip1 && i != skip2) five[n++] = deck[i];
        best = std::max(best, eval5(five));
      }
    ASSERT_EQ(eval7(deck.data()), best) << "trial " << trial;
  }
}

TEST(Eval, SlowFiveCardHasExactly7462Classes) {
  std::unordered_set<HandRank> distinct;
  Card c[5];
  for (c[0] = 0; c[0] < 52; ++c[0])
    for (c[1] = c[0] + 1; c[1] < 52; ++c[1])
      for (c[2] = c[1] + 1; c[2] < 52; ++c[2])
        for (c[3] = c[2] + 1; c[3] < 52; ++c[3])
          for (c[4] = c[3] + 1; c[4] < 52; ++c[4]) distinct.insert(eval5(c));
  EXPECT_EQ(distinct.size(), 7462u);
}

TEST(Eval, SlowSevenCardCategoryCounts) {
  std::array<long long, 9> counts{};
  Card c[7];
  for (c[0] = 0; c[0] < 52; ++c[0])
    for (c[1] = c[0] + 1; c[1] < 52; ++c[1])
      for (c[2] = c[1] + 1; c[2] < 52; ++c[2])
        for (c[3] = c[2] + 1; c[3] < 52; ++c[3])
          for (c[4] = c[3] + 1; c[4] < 52; ++c[4])
            for (c[5] = c[4] + 1; c[5] < 52; ++c[5])
              for (c[6] = c[5] + 1; c[6] < 52; ++c[6]) ++counts[category(eval7(c))];
  EXPECT_EQ(counts[HighCard], 23294460);
  EXPECT_EQ(counts[Pair], 58627800);
  EXPECT_EQ(counts[TwoPair], 31433400);
  EXPECT_EQ(counts[Trips], 6461620);
  EXPECT_EQ(counts[Straight], 6180020);
  EXPECT_EQ(counts[Flush], 4047644);
  EXPECT_EQ(counts[FullHouse], 3473184);
  EXPECT_EQ(counts[Quads], 224848);
  EXPECT_EQ(counts[StraightFlush], 41584);
}
