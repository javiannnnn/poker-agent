#include "abstraction/features.h"

#include <gtest/gtest.h>

#include <array>
#include <numeric>
#include <random>

#include "abstraction/indexer.h"
#include "engine/equity.h"

using namespace pk;

namespace {
// Deals 2 hole + n board cards without replacement.
void deal(std::mt19937_64& rng, int n, Card hole[2], Card board[5]) {
  std::array<Card, 52> deck;
  std::iota(deck.begin(), deck.end(), Card{0});
  for (int i = 0; i < 2 + n; ++i) {
    std::uniform_int_distribution<int> d(i, 51);
    std::swap(deck[i], deck[d(rng)]);
  }
  hole[0] = deck[0], hole[1] = deck[1];
  for (int i = 0; i < n; ++i) board[i] = deck[2 + i];
}

int combos_of_class(const HandIndexer& ix, int cls) {
  Card h[2];
  ix.unindex(0, cls, h, nullptr);
  if (rank(h[0]) == rank(h[1])) return 6;
  return suit(h[0]) == suit(h[1]) ? 4 : 12;
}

int cluster_of(std::string_view hand) {
  auto c = parse_cards(hand);
  return preflop_clusters().cluster_of_pair[c[0] * 52 + c[1]];
}

const RiverEhsFn kExact = [](const Card h[2], const Card b[5]) {
  return static_cast<float>(river_ehs(h, b));
};
}  // namespace

TEST(Features, RiverEhsOfNutsIsOne) {
  auto hole = parse_cards("AsKs"), board = parse_cards("QsJsTs2c3d");
  EXPECT_DOUBLE_EQ(river_ehs(hole.data(), board.data()), 1.0);
}

TEST(Features, RiverEhsMatchesMonteCarlo) {
  std::mt19937_64 rng(5);
  for (int t = 0; t < 20; ++t) {
    Card hole[2], board[5];
    deal(rng, 5, hole, board);
    std::vector<Card> b(board, board + 5);
    EXPECT_NEAR(river_ehs(hole, board), equity_vs_random(hole, b, 200000, t + 1), 0.005);
  }
}

TEST(Features, PreflopClustersAreBalancedAndMonotone) {
  HandIndexer ix;
  const auto& pc = preflop_clusters();
  EXPECT_EQ(cluster_of("AsAh"), 7);
  EXPECT_EQ(cluster_of("7c2d"), 0);
  EXPECT_EQ(cluster_of("2d7c"), 0);
  std::array<int, 8> weight{};
  std::array<double, 8> lo, hi;
  lo.fill(2.0);
  hi.fill(-1.0);
  for (int cls = 0; cls < 169; ++cls) {
    Card h[2];
    ix.unindex(0, cls, h, nullptr);
    double eq = equity_vs_random(h, {}, 100000, 1);
    int c = pc.cluster_of_class[cls];
    weight[c] += combos_of_class(ix, cls);
    lo[c] = std::min(lo[c], eq);
    hi[c] = std::max(hi[c], eq);
  }
  for (int c = 0; c < 8; ++c) {
    EXPECT_GE(weight[c], 130) << c;
    EXPECT_LE(weight[c], 200) << c;
    if (c > 0) {
      EXPECT_LE(hi[c - 1], lo[c]) << c;
    }
  }
}

TEST(Features, OchsWeightedMeanEqualsEhs) {
  std::mt19937_64 rng(6);
  const auto& pc = preflop_clusters();
  for (int t = 0; t < 20; ++t) {
    Card hole[2], board[5];
    deal(rng, 5, hole, board);
    CardMask dead = card_bit(hole[0]) | card_bit(hole[1]);
    for (Card c : board) dead |= card_bit(c);
    std::array<int, 8> live{};
    for (int a = 0; a < 52; ++a)
      for (int b = a + 1; b < 52; ++b)
        if (!(dead & (card_bit(a) | card_bit(b)))) ++live[pc.cluster_of_pair[a * 52 + b]];
    auto ochs = river_ochs(hole, board);
    double num = 0, den = 0;
    for (int c = 0; c < 8; ++c) num += ochs[c] * live[c], den += live[c];
    EXPECT_NEAR(num / den, river_ehs(hole, board), 1e-5);
  }
}

TEST(Features, HistogramsSumToOne) {
  std::mt19937_64 rng(7);
  Card hole[2], board[5];
  deal(rng, 4, hole, board);
  Histogram h = turn_histogram(hole, board, kExact);
  EXPECT_NEAR(std::accumulate(h.begin(), h.end(), 0.0), 1.0, 1e-5);
  deal(rng, 3, hole, board);
  h = flop_histogram(hole, board, kExact);
  EXPECT_NEAR(std::accumulate(h.begin(), h.end(), 0.0), 1.0, 1e-5);
}

TEST(Features, TurnNutsPutsAllMassInTopBin) {
  auto hole = parse_cards("AsKs"), board = parse_cards("QsJsTs2c");
  Histogram h = turn_histogram(hole.data(), board.data(), kExact);
  EXPECT_NEAR(h[kHistBins - 1], 1.0, 1e-6);
}

TEST(Features, FlopHistogramMeanMatchesFlopEquity) {
  std::mt19937_64 rng(8);
  for (int t = 0; t < 5; ++t) {
    Card hole[2], board[5];
    deal(rng, 3, hole, board);
    Histogram h = flop_histogram(hole, board, kExact);
    double mean = 0;
    for (int i = 0; i < kHistBins; ++i) mean += h[i] * (i + 0.5) / kHistBins;
    std::vector<Card> b(board, board + 3);
    EXPECT_NEAR(mean, equity_vs_random(hole, b, 200000, t + 1), 0.02);
  }
}

TEST(Features, EarthMoversDistance) {
  const float a[3] = {1, 0, 0}, b[3] = {0, 0, 1};
  EXPECT_FLOAT_EQ(emd(a, b, 3), 2.0f);
  EXPECT_FLOAT_EQ(emd(a, a, 3), 0.0f);
}
