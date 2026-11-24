#pragma once

#include <cstdint>
#include <vector>

#include "engine/cards.h"

namespace pk {

// Monte Carlo probability that `hole` beats a uniformly random opponent hand
// (ties count 1/2), with the board completed at random. Board has 0..5 cards.
double equity_vs_random(const Card hole[2], const std::vector<Card>& board, int iters,
                        uint64_t seed);

// The 1326 two-card combos, index order c0 < c1 lexicographic (as itertools.combinations).
constexpr int kNumCombos = 1326;
struct Combo {
  Card c[2];
};
const std::vector<Combo>& combos();

// Exact showdown equity of `hole` against opponent combos weighted by `weights`
// (size kNumCombos), averaging over every completion of a 3..5 card board (ties 1/2).
// Combos sharing a card with hole/board/runout are skipped. Throws if no weight remains.
double equity_vs_range(const Card hole[2], const std::vector<Card>& board,
                       const std::vector<double>& weights);

}  // namespace pk
