#pragma once

#include <cstdint>
#include <vector>

#include "engine/cards.h"

namespace pk {

// Monte Carlo probability that `hole` beats a uniformly random opponent hand
// (ties count 1/2), with the board completed at random. Board has 0..5 cards.
double equity_vs_random(const Card hole[2], const std::vector<Card>& board, int iters,
                        uint64_t seed);

}  // namespace pk
