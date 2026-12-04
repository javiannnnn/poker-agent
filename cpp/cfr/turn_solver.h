#pragma once

#include <array>
#include <atomic>
#include <mutex>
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
  bool multi_continuation = true;   // Pluribus-style 4 biased river continuations
  float cont_bias = 5.0f;           // multiplier for fold/call/raise continuation biases
  bool safe_resolving = true;       // CFR-D reach gadget at turn root
};

// Default turn subgame config derived from river config (used by SearchPolicy and MatchBotSpec).
TurnSolverConfig default_turn_cfg(const RiverSolverConfig& cfg);

// Per-turn-board precomputed 48-river-card ranks, sorted combo order, and blueprint river buckets.
struct TurnBoardCache {
  struct CardEntry {
    Card card = 0;
    std::vector<int> full_order;  // non-clashing combos in 0..kNumCombos-1 sorted by rank ascending
    std::array<uint32_t, kNumCombos> rank{};
    std::array<uint16_t, kNumCombos> bucket{};
  };

  void ensure_built(const Card board[4], const BlueprintPolicy& bp) const;
  bool matches(const Card board[4], const void* abs_id) const;

  mutable std::mutex mu_;
  mutable std::atomic<bool> built_{false};
  mutable std::array<Card, 4> board_{};
  mutable const void* abs_id_ = nullptr;
  mutable std::vector<CardEntry> cards_;
};

class TurnSolution {
 public:
  static TurnSolution solve(const HandState& root, const Card board[4], const Range& ranges,
                            const std::vector<Action>& path, const BlueprintPolicy& bp,
                            const TurnSolverConfig& cfg,
                            const TurnBoardCache* board_cache = nullptr,
                            const std::vector<float>* opp_alt_values = nullptr,
                            int gadget_player = -1);

  // Blueprint counterfactual values for `target_player` at turn `root` against `ranges[1 - target_player]`.
  static std::vector<float> blueprint_cfv(const HandState& root, const Card board[4],
                                          const Range& ranges, const BlueprintPolicy& bp,
                                          int target_player,
                                          const TurnBoardCache* board_cache = nullptr);

  int find(const std::vector<Action>& actions) const;
  int player(int node) const { return nodes_[node].player; }
  const std::vector<Action>& actions(int node) const { return nodes_[node].actions; }
  float prob(int node, int action, int combo) const;
  size_t num_nodes() const { return nodes_.size(); }
  size_t num_active() const { return num_active_; }
  bool has_off_tree() const { return has_off_tree_; }

 private:
  friend class TurnSolverTestPeer;

  struct TreeNode {
    int player = -1;  // -1 for terminal or river leaf
    int folder = -1;  // terminal by fold: seat that folded
    bool is_river_leaf = false;
    int leaf_idx = -1;
    int contrib[2] = {0, 0};
    std::vector<Action> actions;
    std::vector<int> children;
    std::vector<BlueprintRiverNode> river_sub;
    std::vector<int> river_sub_bp_idx;  // parallel to river_sub: index into bp_strat_
    size_t offset = 0;
  };

  struct RiverCardData {
    Card card = 0;
    std::vector<uint8_t> clashes;           // per active_idx: 1 if hole clashes with river card
    std::vector<uint32_t> rank;             // per active_idx: 7-card rank
    std::vector<uint16_t> bucket;           // per active_idx: local bucket index (0..K-1)
    std::vector<int> order;                 // non-clashing active indices sorted by rank ascending
    std::vector<uint8_t> ord_c0, ord_c1;    // hole cards in `order` order
    std::vector<uint16_t> card_local_buckets;  // distinct local buckets on this river card
    std::vector<uint16_t> ord_cbucket;      // per-card bucket index (0..k_ri-1) in `order` order
    std::vector<int> rank_groups;           // rank-group boundaries in `order`, ending with order.size()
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
             bool on_path, const BlueprintPolicy& bp, const TurnSolverConfig& cfg);
  static TurnSolution solve_impl(const HandState& root, const Card board[4], const Range& ranges,
                                 const std::vector<Action>& path, const BlueprintPolicy& bp,
                                 const TurnSolverConfig& cfg, const TurnBoardCache* board_cache,
                                 bool keep_scratch,
                                 const std::vector<float>* opp_alt_values = nullptr,
                                 int gadget_player = -1);
  void cfr(int n, int p, int depth, int iter, const float* opp_reach,
           const std::vector<int>& river_idxs, float* v_out);
  void terminal_or_leaf(int n, int p, const float* opp_reach, const std::vector<int>& river_idxs,
                        float* out) const;
  void ensure_leaf_full(int n) const;
  const CardMat& ensure_leaf_card(int n, int ri) const;
  void eval_river_leaf_matrix(int n, int p, int ri, float scale, const float* opp_reach,
                              float* v_accum) const;
  void eval_showdown_on_river(int ri, double pay, const float* opp_reach, float* out) const;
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
      mat_ord_w_, mat_cont_best_;
  int num_cont_ = 1;
  float cont_bias_ = 5.0f;
  std::vector<int> active_combos_;
  mutable std::vector<LeafCache> leaves_;
  int num_leaves_ = 0;
  const BlueprintPolicy* bp_ = nullptr;
  std::vector<uint32_t> local_bp_nodes_;
  std::vector<uint16_t> local_buckets_;
  mutable std::vector<uint8_t> bp_node_loaded_;
  mutable std::vector<float> bp_strat_;  // flat table: ((bp_idx * bp_bucket_stride_) + bucket) * bp_action_stride_
  size_t bp_bucket_stride_ = 0;
  size_t bp_action_stride_ = 0;
  size_t num_active_ = 0;
  std::array<int16_t, kNumCombos> combo_to_active_{};
  std::vector<uint8_t> active_c0_, active_c1_;
  std::array<std::vector<float>, 2> compact_range_;
  std::vector<RiverCardData> river_cards_;
  bool has_off_tree_ = false;
};

}  // namespace pk
