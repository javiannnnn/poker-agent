#pragma once

#include <array>
#include <vector>

#include "cfr/policy.h"
#include "cfr/river_solver.h"
#include "engine/equity.h"
#include "engine/game.h"

namespace pk {

// Real-time depth-limited flop re-solving: CFR on the flop over sampled (turn, river)
// runouts with blueprint turn-root continuation values at turn leaves.
struct FlopSolverConfig {
  std::vector<double> first_bet{0.33, 0.75};
  std::vector<double> raise{1.0};
  int max_raises = 2;
  int iterations = 60;
  int turn_samples = 8;  // runouts per iteration (<=0 or >=49 uses all 49)
  bool safe_resolving = true;
};

FlopSolverConfig default_flop_cfg(const RiverSolverConfig& cfg);

class FlopSolution {
 public:
  static FlopSolution solve(const HandState& root, const Card board[3], const Range& ranges,
                            const std::vector<Action>& path, const BlueprintPolicy& bp,
                            const FlopSolverConfig& cfg,
                            const std::vector<float>* opp_alt_values = nullptr,
                            int gadget_player = -1);

  static std::vector<float> blueprint_cfv(const HandState& root, const Card board[3],
                                          const Range& ranges, const BlueprintPolicy& bp,
                                          int target_player);

  int find(const std::vector<Action>& actions) const;
  int player(int node) const { return nodes_[node].player; }
  const std::vector<Action>& actions(int node) const { return nodes_[node].actions; }
  float prob(int node, int action, int combo) const;
  size_t num_nodes() const { return nodes_.size(); }
  size_t num_active() const { return num_active_; }
  bool has_off_tree() const { return has_off_tree_; }

 private:
  struct TreeNode {
    int player = -1;  // -1 for terminal or turn leaf
    int folder = -1;  // terminal by fold: seat that folded
    bool is_turn_leaf = false;
    int leaf_idx = -1;
    int contrib[2] = {0, 0};
    std::vector<Action> actions;
    std::vector<int> children;
    std::vector<BlueprintRiverNode> turn_sub;
    std::vector<int> turn_sub_bp_idx;
    size_t offset = 0;
  };

  struct RunoutData {
    Card turn_card = 0;
    Card river_card = 0;
    std::vector<uint8_t> clashes;
    std::vector<uint32_t> rank;
    std::vector<uint16_t> bucket;
    std::vector<int> order;
    std::vector<uint8_t> ord_c0, ord_c1;
    std::vector<uint16_t> card_local_buckets;
    std::vector<uint16_t> ord_cbucket;
    std::vector<int> rank_groups;
  };

  struct CardMat {
    bool built = false;
    int stride = 0;
    std::vector<float> F0, S0, F1, S1;
  };

  struct LeafCache {
    bool full_built = false;
    std::vector<float> F0, S0;
    std::vector<CardMat> by_card;
  };

  void build(const HandState& st, int raises, const std::vector<Action>& path, size_t depth,
             bool on_path, const BlueprintPolicy& bp, const FlopSolverConfig& cfg);
  static FlopSolution solve_impl(const HandState& root, const Card board[3], const Range& ranges,
                                 const std::vector<Action>& path, const BlueprintPolicy& bp,
                                 const FlopSolverConfig& cfg, bool keep_scratch,
                                 const std::vector<float>* opp_alt_values = nullptr,
                                 int gadget_player = -1);
  void cfr(int n, int p, int depth, int iter, const float* opp_reach,
           const std::vector<int>& runout_idxs, float* v_out);
  void terminal_or_leaf(int n, int p, const float* opp_reach, const std::vector<int>& runout_idxs,
                        float* out) const;
  void ensure_leaf_full(int n) const;
  const CardMat& ensure_leaf_card(int n, int ri) const;
  void eval_turn_leaf_matrix(int n, int p, int ri, float scale, const float* opp_reach,
                             float* v_accum) const;
  void eval_showdown_on_runout(int ri, double pay, const float* opp_reach, float* out) const;
  void current_strategy(int n, float* out) const;
  void ensure_bp_node(int li) const;

  std::vector<TreeNode> nodes_;
  std::vector<float> regret_, strat_sum_;
  std::vector<float> sigma_buf_, val_buf_, reach_buf_;
  std::vector<double> pos_cum_;
  std::vector<int> last_disc_iter_;
  int max_depth_ = 0;
  size_t max_actions_ = 1;
  mutable std::vector<float> mat_T_all_, mat_C_all_, mat_U_total_, mat_U_card_, mat_fold_base_,
      mat_ord_w_;
  mutable std::vector<LeafCache> leaves_;
  int num_leaves_ = 0;
  const BlueprintPolicy* bp_ = nullptr;
  std::vector<uint32_t> local_bp_nodes_;
  std::vector<uint16_t> local_buckets_;
  mutable std::vector<uint8_t> bp_node_loaded_;
  mutable std::vector<float> bp_strat_;
  size_t bp_bucket_stride_ = 0;
  size_t bp_action_stride_ = 0;
  size_t num_active_ = 0;
  std::array<int16_t, kNumCombos> combo_to_active_{};
  std::vector<int> active_combos_;
  std::vector<uint8_t> active_c0_, active_c1_;
  std::array<std::vector<float>, 2> compact_range_;
  std::vector<RunoutData> runouts_;
  bool has_off_tree_ = false;
};

}  // namespace pk
