#pragma once

#include <cstdint>

#include "engine/cards.h"

namespace pk {

// Higher = stronger; equal = tie. Layout: category << 20 | five 4-bit rank kickers.
using HandRank = uint32_t;

enum Category {
  HighCard = 0,
  Pair,
  TwoPair,
  Trips,
  Straight,
  Flush,
  FullHouse,
  Quads,
  StraightFlush
};

HandRank eval5(const Card c[5]);
HandRank eval7(const Card c[7]);
inline Category category(HandRank r) { return static_cast<Category>(r >> 20); }

// Precomputed 5-card board state for fast repeated 7-card evaluations on the same board.
struct BoardEvalState {
  uint16_t suit_mask[4] = {};
  uint16_t m1 = 0, m2 = 0, m3 = 0, m4 = 0;

  static BoardEvalState from_board(const Card board[5]);
  HandRank eval_with(Card c0, Card c1) const;
};

}  // namespace pk
