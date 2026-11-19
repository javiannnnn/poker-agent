#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "engine/cards.h"

namespace pk {

// Exact probability that hole+board beats a uniformly random live opponent hand
// (990 hands on the river), ties counting 1/2.
double river_ehs(const Card hole[2], const Card board[5]);

// The 169 preflop classes, sorted by equity vs a random hand and cut into 8
// consecutive groups of ~equal combo weight. Cluster 0 = weakest.
constexpr int kNumOpponentClusters = 8;
struct PreflopClusters {
  std::array<uint8_t, 169> cluster_of_class;
  std::array<uint8_t, 52 * 52> cluster_of_pair;  // [a * 52 + b], both orders filled
};
const PreflopClusters& preflop_clusters();

// River EHS against opponents restricted to each preflop cluster (0.5 if a
// cluster has no live combos).
std::array<float, kNumOpponentClusters> river_ochs(const Card hole[2], const Card board[5]);

constexpr int kHistBins = 30;
using Histogram = std::array<float, kHistBins>;
using RiverEhsFn = std::function<float(const Card hole[2], const Card board[5])>;

// Distribution of river EHS over every runout (46 rivers / 1081 turn+river pairs).
Histogram turn_histogram(const Card hole[2], const Card board[4], const RiverEhsFn& ehs);
Histogram flop_histogram(const Card hole[2], const Card board[3], const RiverEhsFn& ehs);

// 1-D earth mover's distance between two histograms: sum of |CDF differences|.
float emd(const float* a, const float* b, int bins);

}  // namespace pk
