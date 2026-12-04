#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "cfr/flop_solver.h"
#include "cfr/policy.h"
#include "cfr/river_solver.h"
#include "cfr/turn_solver.h"

namespace pk {

// Blueprint before the turn; on the turn, depth-limited subgame solving with blueprint
// river-root EVs; on the river, exact subgame re-solving. Both players' ranges come
// from Bayes over the real history, and solved trees include every real action so far.
class SearchPolicy {
 public:
  SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg);
  SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg, TurnSolverConfig turn_cfg);
  SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg, TurnSolverConfig turn_cfg,
               FlopSolverConfig flop_cfg);

  std::vector<std::pair<Action, float>> action_probs(const HandState& real, const Card hole[2],
                                                     const Card* board) const;
  std::vector<float> range_probs(const HandState& real, const Card* board, const Action& a) const;
  Action act(const HandState& real, const Card hole[2], const Card* board, std::mt19937_64& rng) const;

  // Both players' ranges at the start of the turn (exposed for tests).
  Range turn_ranges(const HandState& real, const Card board[4]) const;
  // Both players' ranges at the start of the river (exposed for tests).
  Range river_ranges(const HandState& real, const Card board[5]) const;
  // Both players' Bayesian ranges up to the current state across any street (0..3).
  Range bayesian_ranges(const HandState& real, const Card* board) const;

  void set_turn_board_cache(std::shared_ptr<const TurnBoardCache> cache) {
    turn_board_cache_ = std::move(cache);
  }

  struct RiverInspection {
    int iterations = 0;
    size_t active_combos = 0;
    size_t num_nodes = 0;
    double solve_ms = 0.0;
    double exploitability_chips = 0.0;
    double exploitability_pot_pct = 0.0;
    std::vector<RiverActionStats> actions;
    std::vector<std::pair<Action, float>> blueprint_probs;
    std::vector<RiverChildSummary> child_summaries;
  };
  RiverInspection inspect_river(const HandState& real, const Card hole[2], const Card* board) const;

 private:
  struct Solved {
    std::shared_ptr<const RiverSolution> sol;
    int node;
  };
  struct SolvedTurn {
    std::shared_ptr<const TurnSolution> sol;
    int node;
  };
  struct SolvedFlop {
    std::shared_ptr<const FlopSolution> sol;
    int node;
  };
  Solved solved(const HandState& real, const Card board[5]) const;
  SolvedTurn solved_turn(const HandState& real, const Card board[4]) const;
  SolvedFlop solved_flop(const HandState& real, const Card board[3]) const;
  Range street_ranges(const HandState& real, const Card* board, int target_street) const;

  const BlueprintPolicy& bp_;
  RiverSolverConfig cfg_;
  TurnSolverConfig turn_cfg_;
  FlopSolverConfig flop_cfg_;
  std::shared_ptr<const TurnBoardCache> turn_board_cache_;
  mutable std::mutex mu_;
  mutable std::map<std::string, std::shared_ptr<const RiverSolution>> cache_;
  mutable std::map<std::string, std::shared_ptr<const TurnSolution>> turn_cache_;
  mutable std::map<std::string, std::shared_ptr<const FlopSolution>> flop_cache_;
  mutable std::map<std::string, Range> range_cache_;
};

}  // namespace pk
