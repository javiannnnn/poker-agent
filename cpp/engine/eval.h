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

}  // namespace pk
