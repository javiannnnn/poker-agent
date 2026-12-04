#pragma once

#include <cstdint>

#include "cfr/flop_solver.h"
#include "cfr/policy.h"
#include "cfr/river_solver.h"
#include "cfr/turn_solver.h"

namespace pk {

struct MatchBotSpec {
  enum class Kind { Blueprint, Search, CheckCall, PotBet, Equity };

  Kind kind = Kind::CheckCall;
  const BlueprintPolicy* blueprint = nullptr;  // non-owning; must outlive play_mirrored_cpp
  RiverSolverConfig river_cfg{};
  TurnSolverConfig turn_cfg = default_turn_cfg(RiverSolverConfig{});
  FlopSolverConfig flop_cfg = default_flop_cfg(RiverSolverConfig{});
  double equity_threshold = 0.6;
  int equity_iters = 2000;
  uint64_t seed = 0;
};

struct MirroredMatchResult {
  int deals = 0;
  int64_t a_chips = 0;
  double bb_per_100 = 0.0;
  double ci95 = 0.0;
};

// Runs `deals` mirrored deals (2 * deals hands) across `threads` worker threads.
// Deals and per-decision RNGs are seeded deterministically from (seed, deal_idx, situation),
// so results are identical across thread counts.
MirroredMatchResult play_mirrored_cpp(const MatchBotSpec& a, const MatchBotSpec& b, int deals,
                                      uint64_t seed, int threads = 1);

}  // namespace pk
