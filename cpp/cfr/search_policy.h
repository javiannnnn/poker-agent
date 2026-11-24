#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "cfr/policy.h"
#include "cfr/river_solver.h"

namespace pk {

// Blueprint before the river; on the river, re-solves the subgame from the start of the
// river with exact cards. Both players' river ranges come from Bayes on the blueprint's
// own action probabilities over the real history, and the solved tree contains every
// real river action so far (so off-tree bets get answered at their real size). Solves
// are cached by (board, history), so act/action_probs/range_probs at one state agree.
class SearchPolicy {
 public:
  SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg);

  std::vector<std::pair<Action, float>> action_probs(const HandState& real, const Card hole[2],
                                                     const Card* board) const;
  std::vector<float> range_probs(const HandState& real, const Card* board, const Action& a) const;
  Action act(const HandState& real, const Card hole[2], const Card* board, std::mt19937_64& rng) const;

  // Both players' ranges at the start of the river (exposed for tests).
  Range river_ranges(const HandState& real, const Card board[5]) const;

 private:
  struct Solved {
    std::shared_ptr<const RiverSolution> sol;
    int node;
  };
  Solved solved(const HandState& real, const Card board[5]) const;

  const BlueprintPolicy& bp_;
  RiverSolverConfig cfg_;
  mutable std::mutex mu_;
  mutable std::map<std::string, std::shared_ptr<const RiverSolution>> cache_;
  mutable std::map<std::string, Range> range_cache_;
};

}  // namespace pk
