#include "abstraction/indexer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <numeric>
#include <random>

using namespace pk;

namespace {
constexpr int kBoardLen[4] = {0, 3, 4, 5};

// Deals 2 + board cards for `street` without replacement.
void deal(std::mt19937_64& rng, int street, Card hole[2], Card board[5]) {
  std::array<Card, 52> deck;
  std::iota(deck.begin(), deck.end(), Card{0});
  for (int i = 0; i < 2 + kBoardLen[street]; ++i) {
    std::uniform_int_distribution<int> d(i, 51);
    std::swap(deck[i], deck[d(rng)]);
  }
  hole[0] = deck[0], hole[1] = deck[1];
  for (int i = 0; i < kBoardLen[street]; ++i) board[i] = deck[2 + i];
}
}  // namespace

TEST(Indexer, StreetSizes) {
  HandIndexer ix;
  EXPECT_EQ(ix.size(0), 169u);
  EXPECT_EQ(ix.size(1), 1286792u);
  EXPECT_EQ(ix.size(2), 13960050u);
  EXPECT_EQ(ix.size(3), 123156254u);
}

TEST(Indexer, PreflopPairsShareIndexAcrossSuits) {
  HandIndexer ix;
  auto aa1 = parse_cards("AsAh"), aa2 = parse_cards("AdAc"), aks = parse_cards("AsKs");
  EXPECT_EQ(ix.index(0, aa1.data(), nullptr), ix.index(0, aa2.data(), nullptr));
  EXPECT_NE(ix.index(0, aa1.data(), nullptr), ix.index(0, aks.data(), nullptr));
}

TEST(Indexer, InvariantUnderSuitPermutation) {
  HandIndexer ix;
  std::mt19937_64 rng(3);
  for (int street = 1; street <= 3; ++street) {
    for (int t = 0; t < 10000; ++t) {
      Card hole[2], board[5], ph[2], pb[5];
      deal(rng, street, hole, board);
      std::array<int, 4> perm = {0, 1, 2, 3};
      std::shuffle(perm.begin(), perm.end(), rng);
      auto map = [&](Card c) { return make_card(rank(c), perm[suit(c)]); };
      for (int i = 0; i < 2; ++i) ph[i] = map(hole[i]);
      for (int i = 0; i < kBoardLen[street]; ++i) pb[i] = map(board[i]);
      ASSERT_EQ(ix.index(street, hole, board), ix.index(street, ph, pb)) << "street " << street;
    }
  }
}

TEST(Indexer, UnindexRoundTrips) {
  HandIndexer ix;
  std::mt19937_64 rng(4);
  for (int street = 0; street <= 3; ++street) {
    std::uniform_int_distribution<uint64_t> pick(0, ix.size(street) - 1);
    for (int t = 0; t < 10000; ++t) {
      uint64_t i = pick(rng);
      Card hole[2], board[5];
      ix.unindex(street, i, hole, board);
      ASSERT_EQ(ix.index(street, hole, board), i);
    }
  }
}

TEST(Indexer, UsesEngineCardEncoding) {
  HandIndexer ix;
  auto aa = parse_cards("AsAh");
  Card hole[2];
  ix.unindex(0, ix.index(0, aa.data(), nullptr), hole, nullptr);
  EXPECT_EQ(rank(hole[0]), 12);
  EXPECT_EQ(rank(hole[1]), 12);
  EXPECT_NE(suit(hole[0]), suit(hole[1]));
}

TEST(Indexer, BoardOrderDoesNotMatterButHoleBoardSplitDoes) {
  HandIndexer ix;
  auto hole = parse_cards("AsKd");
  auto b1 = parse_cards("2c7h9dJsQh"), b2 = parse_cards("Qh9dJs2c7h");
  EXPECT_EQ(ix.index(3, hole.data(), b1.data()), ix.index(3, hole.data(), b2.data()));
  auto swapped_hole = parse_cards("As2c"), swapped_board = parse_cards("Kd7h9dJsQh");
  EXPECT_NE(ix.index(3, hole.data(), b1.data()), ix.index(3, swapped_hole.data(), swapped_board.data()));
}

TEST(Indexer, RejectsDuplicateOrInvalidCards) {
  HandIndexer ix;
  auto hole = parse_cards("AsAs"), board = parse_cards("2c7h9dJsQh");
  EXPECT_THROW(ix.index(3, hole.data(), board.data()), std::invalid_argument);
  auto hole2 = parse_cards("AsKd"), board2 = parse_cards("Kd7h9dJsQh");
  EXPECT_THROW(ix.index(3, hole2.data(), board2.data()), std::invalid_argument);
  const Card bad[2] = {52, 0};
  EXPECT_THROW(ix.index(0, bad, nullptr), std::invalid_argument);
}
