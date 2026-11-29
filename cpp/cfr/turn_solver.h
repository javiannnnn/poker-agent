#pragma once

#include <array>
#include <vector>

#include "cfr/policy.h"
#include "cfr/river_solver.h"
#include "engine/equity.h"
#include "engine/game.h"

namespace pk {

// Real-time depth-limited turn re-solving: exact-card CFR on the turn with
// blueprint river-root continuation values at river leaves.
struct TurnSolverConfig {
  std::vector<double> first_bet{0.33, 0.5, 0.75, 1.0, 1.5};
  std::vector<double> raise{0.5, 1.0};
  int max_raises = 2;
  int iterations = 150;
  int river_samples = 8;  // river cards per iteration (<=0 or >=48 uses all 48)
};

class TurnSolution {
 public:
  static TurnSolution solve(const HandState& root, const Card board[4], const Range& ranges,
                            const std::vector<Action>& path, const BlueprintPolicy& bp,
                            const TurnSolverConfig& cfg);

  int find(const std::vector<Action>& actions) const;
  int player(int node) const { return nodes_[node].player; }
  const std::vector<Action>& actions(int node) const { return nodes_[node].actions; }
  float prob(int node, int action, int combo) const;
  size_t num_nodes() const { return nodes_.size(); }
  size_t num_active() const { return num_active_; }

 private:
  struct TreeNode {
    int player = -1;  // -1 for terminal or river leaf
    int folder = -1;  // terminal by fold: seat that folded
    bool is_river_leaf = false;
    int contrib[2] = {0, 0};
    std::vector<Action> actions;
    std::vector<int> children;
    std::vector<BlueprintRiverNode> river_sub;
    size_t offset = 0;
  };

  struct RiverCardData {
    Card card = 0;
    std::vector<uint8_t> clashes;   // per active_idx: 1 if hole clashes with river card
    std::vector<uint32_t> rank;     // per active_idx: 7-card rank
    std::vector<uint16_t> bucket;   // per active_idx: blueprint river bucket
    std::vector<int> order;         // non-clashing active indices sorted by rank ascending
  };

  void build(const HandState& st, int raises, const std::vector<Action>& path, size_t depth,
             bool on_path, const BlueprintPolicy& bp, const TurnSolverConfig& cfg);
  void cfr(int n, int p, const float* opp_reach, const BlueprintPolicy& bp,
           const std::vector<int>& river_idxs, float pos_w, float neg_w, float strat_w);
  void terminal_or_leaf(int n, int p, const float* opp_reach, const BlueprintPolicy& bp,
                        const std::vector<int>& river_idxs, float* out) const;
  void eval_river_subtree(const std::vector<BlueprintRiverNode>& sub, int sn, int p, int ri,
                          const float* opp_reach, const BlueprintPolicy& bp, float* out) const;
  void eval_showdown_on_river(int ri, double pay, const float* opp_reach, float* out) const;
  void current_strategy(int n, float* out) const;

  std::vector<TreeNode> nodes_;
  std::vector<float> regret_, strat_sum_, sigma_;
  std::vector<std::vector<float>> val_, reach_;
  mutable std::vector<float> tmp_sum_, tmp_masked_reach_, tmp_leaf_v_, sub_probs_;
  mutable std::vector<std::vector<float>> sub_val_, sub_reach_;
  size_t num_active_ = 0;
  std::array<int16_t, kNumCombos> combo_to_active_{};
  std::vector<uint8_t> active_c0_, active_c1_;
  std::array<std::vector<float>, 2> compact_range_;
  std::vector<RiverCardData> river_cards_;
};

}  // namespace pk
