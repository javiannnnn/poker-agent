#pragma once

#include <array>
#include <vector>

#include "engine/equity.h"
#include "engine/game.h"

namespace pk {

// Real-time river re-solving: exact-card CFR over all 1326 combos for both players.
struct RiverSolverConfig {
  std::vector<double> first_bet{0.33, 0.5, 0.75, 1.0, 1.5};  // pot fractions, first bet
  std::vector<double> raise{0.5, 1.0};                       // pot fractions, raises
  int max_raises = 2;  // sized bets/raises on the river; all-in is always offered
  int iterations = 200;  // ~0.6% of the pot exploitable on uniform ranges
  bool safe_resolving = true;  // CFR-D reach gadget at river root
};

using Range = std::array<std::vector<float>, 2>;  // per seat, kNumCombos reach weights

struct RiverActionStats {
  Action action;
  float prob = 0.0f;
  double ev_bb = 0.0;
  double win_pct = 0.0;
  double fold_eq_pct = 0.0;
  double showdown_eq_pct = 0.0;
};

struct RiverChildSummary {
  Action branch;
  std::vector<std::pair<Action, float>> responses;
};

// Discounted CFR (alpha 1.5, beta 0, gamma 2) on a river subgame whose root is `root`
// (a river state) and whose tree contains every action of `path` (real actions from
// root, inserted where the bet sizes would miss them). Ranges must zero combos that
// clash with the board.
class RiverSolution {
 public:
  static RiverSolution solve(const HandState& root, const Card board[5], const Range& ranges,
                             const std::vector<Action>& path, const RiverSolverConfig& cfg,
                             const std::vector<float>* opp_alt_values = nullptr,
                             int gadget_player = -1);

  // Node reached from the root by `actions`, or -1 if the tree doesn't contain it.
  int find(const std::vector<Action>& actions) const;
  int player(int node) const { return nodes_[node].player; }
  const std::vector<Action>& actions(int node) const { return nodes_[node].actions; }
  // Average strategy: probability that `combo` takes action i at `node` (uniform-free:
  // a combo the player never reaches gets the passive action).
  float prob(int node, int action, int combo) const;
  // Mean over both players of how much a best response gains against the average
  // strategy, in chips per (compatible) deal. 0 at equilibrium.
  double exploitability() const;
  size_t num_nodes() const { return nodes_.size(); }
  size_t num_active() const { return num_active_; }
  bool has_off_tree() const { return has_off_tree_; }
  std::vector<RiverActionStats> action_stats(int node, int combo, int big_blind) const;
  std::vector<RiverChildSummary> child_summaries(int node) const;

 private:
  struct TreeNode {
    int player = -1;  // -1 terminal
    int folder = -1;  // terminal by fold: seat that folded
    int contrib[2] = {0, 0};
    std::vector<Action> actions;
    std::vector<int> children;
    size_t offset = 0;  // into regret/strategy arrays, num_actions * kNumCombos
  };
  using Vec = std::vector<double>;

  void build(const HandState& st, int raises, const std::vector<Action>& path, size_t depth,
             bool on_path, const RiverSolverConfig& cfg);
  // Writes the traverser's counterfactual values at node n into v_out.
  void cfr(int n, int p, int depth, int iter, int total_iters, const float* opp_reach,
           float* v_out);
  Vec best_response(int n, int p, const Vec& opp_reach) const;
  void terminal(int n, int p, const float* opp_reach, float* out) const;
  void current_strategy(int n, float* out) const;
  float prob_active(int n, int action, int active_idx) const;

  std::vector<TreeNode> nodes_;
  std::vector<float> regret_, strat_sum_;
  std::vector<float> sigma_buf_, val_buf_, reach_buf_;  // depth-indexed flat CFR scratch
  std::vector<double> pos_cum_;
  std::vector<int> last_disc_iter_;
  int max_depth_ = 0;
  size_t max_actions_ = 1;
  size_t num_active_ = 0;
  std::array<int16_t, kNumCombos> combo_to_active_{};
  std::vector<uint8_t> active_c0_, active_c1_;
  std::vector<uint32_t> active_rank_;
  std::vector<int> rank_groups_;
  std::array<std::vector<float>, 2> compact_range_;
  bool has_off_tree_ = false;
};

}  // namespace pk
