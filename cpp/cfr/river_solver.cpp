#include "cfr/river_solver.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "cfr/betting.h"
#include "engine/eval.h"

namespace pk {
namespace {

bool same(const Action& a, const Action& b) { return a.kind == b.kind && (a.kind != Action::Bet || a.to == b.to); }

int seat_idx(Seat s) { return static_cast<int>(s); }

// Sum of opp_reach over combos sharing no card with each combo: total - per-card sums
// + the combo itself (subtracted twice).
struct Blockers {
  double total = 0;
  double card[52] = {};
  void add(uint8_t c0, uint8_t c1, double w) {
    total += w;
    card[c0] += w;
    card[c1] += w;
  }
  double compatible(uint8_t c0, uint8_t c1, double self) const {
    return total - card[c0] - card[c1] + self;
  }
};

struct BlockersF {
  float total = 0.0f;
  float card[52] = {};
  void add(uint8_t c0, uint8_t c1, float w) {
    total += w;
    card[c0] += w;
    card[c1] += w;
  }
  float compatible(uint8_t c0, uint8_t c1, float self) const {
    return total - card[c0] - card[c1] + self;
  }
};

}  // namespace

RiverSolution RiverSolution::solve(const HandState& root, const Card board[5], const Range& ranges,
                                   const std::vector<Action>& path, const RiverSolverConfig& cfg,
                                   const std::vector<float>* opp_alt_values, int gadget_player) {
  if (root.street() != 3 || root.is_terminal()) throw std::invalid_argument("root must be a live river state");
  for (const auto& r : ranges)
    if (r.size() != kNumCombos) throw std::invalid_argument("range must have 1326 weights");

  RiverSolution s;
  s.combo_to_active_.fill(-1);

  CardMask used = 0;
  for (int i = 0; i < 5; ++i) used |= card_bit(board[i]);
  const BoardEvalState bs = BoardEvalState::from_board(board);
  std::vector<std::pair<uint32_t, int>> active;
  active.reserve(kNumCombos);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    if (ranges[0][k] <= 0.0f && ranges[1][k] <= 0.0f) continue;
    active.emplace_back(bs.eval_with(c.c[0], c.c[1]), k);
  }
  std::sort(active.begin(), active.end());

  const size_t m = active.size();
  s.num_active_ = m;
  s.active_c0_.resize(m);
  s.active_c1_.resize(m);
  s.active_rank_.resize(m);
  s.compact_range_[0].resize(m);
  s.compact_range_[1].resize(m);
  for (size_t idx = 0; idx < m; ++idx) {
    const int k = active[idx].second;
    const Combo& c = combos()[k];
    s.combo_to_active_[k] = static_cast<int16_t>(idx);
    s.active_c0_[idx] = c.c[0];
    s.active_c1_[idx] = c.c[1];
    s.active_rank_[idx] = active[idx].first;
    s.compact_range_[0][idx] = ranges[0][k];
    s.compact_range_[1][idx] = ranges[1][k];
  }
  for (size_t i = 0; i < m;) {
    s.rank_groups_.push_back(static_cast<int>(i));
    const uint32_t rk = s.active_rank_[i];
    while (i < m && s.active_rank_[i] == rk) ++i;
  }
  s.rank_groups_.push_back(static_cast<int>(m));

  int raises = 0;  // sized bets already made on this street
  {
    const std::string as = root.action_string();
    const size_t slash = as.rfind('/');
    for (size_t i = slash == std::string::npos ? 0 : slash; i < as.size(); ++i) raises += as[i] == 'b';
  }
  s.build(root, raises, path, 0, true, cfg);
  if (m == 0) return s;

  size_t total = 0;
  for (auto& n : s.nodes_) n.offset = total, total += n.actions.size() * m;
  s.regret_.assign(total, 0.0f);
  s.strat_sum_.assign(total, 0.0f);
  const size_t d_slots = static_cast<size_t>(s.max_depth_ + 1);
  s.sigma_buf_.assign(d_slots * s.max_actions_ * m, 0.0f);
  s.val_buf_.assign(d_slots * s.max_actions_ * m, 0.0f);
  s.reach_buf_.assign(d_slots * m, 0.0f);
  s.last_disc_iter_.assign(s.nodes_.size(), 0);
  s.pos_cum_.resize(static_cast<size_t>(std::max(0, cfg.iterations)) + 1, 1.0);
  for (int t = 1; t <= cfg.iterations; ++t) {
    const double ta = std::pow(t, 1.5);
    s.pos_cum_[t] = s.pos_cum_[t - 1] * (ta / (ta + 1.0));
  }

  const bool use_gadget = (gadget_player == 0 || gadget_player == 1) && opp_alt_values != nullptr &&
                          opp_alt_values->size() == kNumCombos;
  std::vector<float> compact_alt_v, gadget_regret, gadget_sigma, opp_enter_reach;
  if (use_gadget) {
    compact_alt_v.resize(m);
    for (size_t idx = 0; idx < m; ++idx) compact_alt_v[idx] = (*opp_alt_values)[active[idx].second];
    gadget_regret.assign(2 * m, 0.0f);
    gadget_sigma.assign(2 * m, 0.5f);
    opp_enter_reach.assign(m, 0.0f);
  }

  std::vector<float> root_v(m, 0.0f);
  for (int t = 1; t <= cfg.iterations; ++t) {
    if (use_gadget) {
      for (size_t h = 0; h < m; ++h) {
        const float r0 = std::max(0.0f, gadget_regret[h]);
        const float r1 = std::max(0.0f, gadget_regret[m + h]);
        const float rsum = r0 + r1;
        gadget_sigma[h] = rsum > 0.0f ? r0 / rsum : 0.5f;
        gadget_sigma[m + h] = rsum > 0.0f ? r1 / rsum : 0.5f;
      }
      const float pos_w = static_cast<float>(s.pos_cum_[t] / s.pos_cum_[t - 1]);
      const float neg_w = 0.5f;
      for (int p = 0; p < 2; ++p) {
        if (p != gadget_player) {
          for (size_t h = 0; h < m; ++h)
            opp_enter_reach[h] = s.compact_range_[gadget_player][h] * gadget_sigma[h];
          s.cfr(0, p, 0, t, cfg.iterations, opp_enter_reach.data(), root_v.data());
        } else {
          s.cfr(0, p, 0, t, cfg.iterations, s.compact_range_[1 - p].data(), root_v.data());
          for (size_t h = 0; h < m; ++h) {
            const float v_enter = root_v[h];
            const float v_term = compact_alt_v[h];
            const float v_g = gadget_sigma[h] * v_enter + gadget_sigma[m + h] * v_term;
            const float x0 = gadget_regret[h] + v_enter - v_g;
            const float x1 = gadget_regret[m + h] + v_term - v_g;
            gadget_regret[h] = x0 * (x0 > 0.0f ? pos_w : neg_w);
            gadget_regret[m + h] = x1 * (x1 > 0.0f ? pos_w : neg_w);
          }
        }
      }
    } else {
      for (int p = 0; p < 2; ++p)
        s.cfr(0, p, 0, t, cfg.iterations, s.compact_range_[1 - p].data(), root_v.data());
    }
  }
  // Playing needs only the average strategy; drop the rest (cached solutions add up).
  for (auto* v : {&s.regret_, &s.sigma_buf_, &s.val_buf_, &s.reach_buf_})
    std::vector<float>().swap(*v);
  std::vector<double>().swap(s.pos_cum_);
  std::vector<int>().swap(s.last_disc_iter_);
  return s;
}

void RiverSolution::build(const HandState& st, int raises, const std::vector<Action>& path, size_t depth,
                          bool on_path, const RiverSolverConfig& cfg) {
  max_depth_ = std::max(max_depth_, static_cast<int>(depth));
  const int id = static_cast<int>(nodes_.size());
  nodes_.emplace_back();
  nodes_[id].contrib[0] = st.committed(Seat::BigBlind);
  nodes_[id].contrib[1] = st.committed(Seat::SmallBlind);
  if (st.is_terminal()) {
    if (st.ended_by_fold()) {
      // The folder is the seat whose last action was the fold: the one who'd act next is the winner.
      nodes_[id].folder = st.committed(Seat::BigBlind) < st.committed(Seat::SmallBlind) ? 0 : 1;
    }
    return;
  }
  nodes_[id].player = seat_idx(st.to_act());

  std::vector<Action> acts;
  const LegalActions la = st.legal();
  if (la.fold) acts.push_back({Action::Fold});
  acts.push_back(la.check ? Action{Action::Check} : Action{Action::Call});
  if (la.bet) {
    std::vector<int> sizes;
    if (raises < cfg.max_raises)
      for (double f : raises == 0 ? cfg.first_bet : cfg.raise) sizes.push_back(bet_to_for_fraction(st, f));
    sizes.push_back(la.max_to);
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    for (int to : sizes) acts.push_back({Action::Bet, to});
  }
  const bool forced = on_path && depth < path.size();
  if (forced && std::none_of(acts.begin(), acts.end(), [&](const Action& a) { return same(a, path[depth]); })) {
    if (!HandState(st).apply(path[depth])) throw std::invalid_argument("illegal action on river path");
    acts.push_back(path[depth]);
    has_off_tree_ = true;
  }
  max_actions_ = std::max(max_actions_, acts.size());
  nodes_[id].actions = acts;
  for (const Action& a : acts) {
    HandState next = st;
    next.apply(a);
    const int child = static_cast<int>(nodes_.size());
    nodes_[id].children.push_back(child);
    build(next, raises + (a.kind == Action::Bet), path, depth + 1, forced && same(a, path[depth]), cfg);
  }
}

int RiverSolution::find(const std::vector<Action>& actions) const {
  int n = 0;
  for (const Action& a : actions) {
    const auto& node = nodes_[n];
    int next = -1;
    for (size_t i = 0; i < node.actions.size(); ++i)
      if (same(node.actions[i], a)) next = node.children[i];
    if (next < 0) return -1;
    n = next;
  }
  return n;
}

void RiverSolution::current_strategy(int n, float* out) const {
  const size_t na = nodes_[n].actions.size();
  const int m = static_cast<int>(num_active_);
  const float* r = &regret_[nodes_[n].offset];
  float sum[kNumCombos];
  float inv[kNumCombos];
  std::fill(sum, sum + m, 0.0f);
  for (size_t a = 0; a < na; ++a) {
    const float* ra = r + a * m;
    float* oa = out + a * m;
    for (int h = 0; h < m; ++h) {
      const float p = ra[h] > 0.0f ? ra[h] : 0.0f;
      oa[h] = p;
      sum[h] += p;
    }
  }
  for (int h = 0; h < m; ++h) inv[h] = sum[h] > 0.0f ? 1.0f / sum[h] : 0.0f;
  const float uniform = 1.0f / static_cast<float>(na);
  for (size_t a = 0; a < na; ++a) {
    float* oa = out + a * m;
    for (int h = 0; h < m; ++h) oa[h] = sum[h] > 0.0f ? oa[h] * inv[h] : uniform;
  }
}

void RiverSolution::terminal(int n, int p, const float* opp_reach, float* v) const {
  const auto& node = nodes_[n];
  const int m = static_cast<int>(num_active_);
  if (node.folder >= 0) {
    BlockersF b;
    for (int k = 0; k < m; ++k) {
      const float w = opp_reach[k];
      if (w > 0.0f) b.add(active_c0_[k], active_c1_[k], w);
    }
    if (b.total <= 0.0f) {
      std::fill(v, v + m, 0.0f);
      return;
    }
    const float pay = static_cast<float>(node.folder == p ? -node.contrib[p] : node.contrib[1 - p]);
    for (int k = 0; k < m; ++k)
      v[k] = pay * b.compatible(active_c0_[k], active_c1_[k], opp_reach[k]);
    return;
  }
  // Showdown: contributions are equal. Single-pass U-trick sweep over precomputed rank groups.
  BlockersF total_all;
  for (int i = 0; i < m; ++i) {
    const float w = opp_reach[i];
    if (w > 0.0f) total_all.add(active_c0_[i], active_c1_[i], w);
  }
  if (total_all.total <= 0.0f) {
    std::fill(v, v + m, 0.0f);
    return;
  }
  const float pay = static_cast<float>(node.contrib[p]);
  BlockersF U;
  U.total = -total_all.total;
  for (int c = 0; c < 52; ++c) U.card[c] = -total_all.card[c];
  const int ng = static_cast<int>(rank_groups_.size()) - 1;
  for (int g = 0; g < ng; ++g) {
    const int i = rank_groups_[g];
    const int j = rank_groups_[g + 1];
    for (int q = i; q < j; ++q) {
      const float w = opp_reach[q];
      if (w > 0.0f) U.add(active_c0_[q], active_c1_[q], w);
    }
    for (int q = i; q < j; ++q) {
      const uint8_t c0 = active_c0_[q], c1 = active_c1_[q];
      v[q] = pay * (U.total - U.card[c0] - U.card[c1]);
    }
    for (int q = i; q < j; ++q) {
      const float w = opp_reach[q];
      if (w > 0.0f) U.add(active_c0_[q], active_c1_[q], w);
    }
  }
}

void RiverSolution::cfr(int n, int p, int depth, int iter, int total_iters, const float* opp_reach,
                        float* v_out) {
  const auto& node = nodes_[n];
  if (node.player < 0) return terminal(n, p, opp_reach, v_out);
  const size_t na = node.actions.size();
  const int m = static_cast<int>(num_active_);
  float* sigma = &sigma_buf_[static_cast<size_t>(depth) * max_actions_ * m];

  if (node.player == p) {
    const int last = last_disc_iter_[n];
    if (last < iter - 1) {
      const int delta = (iter - 1) - last;
      const float pos_catch = static_cast<float>(pos_cum_[iter - 1] / pos_cum_[last]);
      const float neg_catch = delta >= 64 ? 0.0f : std::ldexp(1.0f, -delta);
      float* r = &regret_[node.offset];
      const size_t len = na * static_cast<size_t>(m);
      for (size_t idx = 0; idx < len; ++idx) {
        const float x = r[idx];
        r[idx] = x * (x > 0.0f ? pos_catch : neg_catch);
      }
    }
    current_strategy(n, sigma);
    std::fill(v_out, v_out + m, 0.0f);
    float* val_base = &val_buf_[static_cast<size_t>(depth) * max_actions_ * m];
    for (size_t a = 0; a < na; ++a) {
      cfr(node.children[a], p, depth + 1, iter, total_iters, opp_reach, val_base + a * m);
    }
    for (size_t a = 0; a < na; ++a) {
      const float* cv = val_base + a * m;
      const float* sa = sigma + a * m;
      for (int h = 0; h < m; ++h) v_out[h] += sa[h] * cv[h];
    }
    const float pos_w = static_cast<float>(pos_cum_[iter] / pos_cum_[iter - 1]);
    const float neg_w = 0.5f;
    float* r = &regret_[node.offset];
    for (size_t a = 0; a < na; ++a) {
      const float* cv = val_base + a * m;
      float* ra = r + a * m;
      for (int h = 0; h < m; ++h) {
        const float x = ra[h] + cv[h] - v_out[h];
        ra[h] = x * (x > 0.0f ? pos_w : neg_w);
      }
    }
    last_disc_iter_[n] = iter;
    return;
  }

  current_strategy(n, sigma);
  std::fill(v_out, v_out + m, 0.0f);
  const float iter_w =
      static_cast<float>((static_cast<double>(iter) * iter) /
                         (static_cast<double>(total_iters + 1) * (total_iters + 1)));
  float* ss = &strat_sum_[node.offset];
  float* cr = &reach_buf_[static_cast<size_t>(depth + 1) * m];
  float* cv = &val_buf_[static_cast<size_t>(depth) * max_actions_ * m];
  for (size_t a = 0; a < na; ++a) {
    const float* sa = sigma + a * m;
    float* sb = ss + a * m;
    bool any = false;
    for (int h = 0; h < m; ++h) {
      const float r = opp_reach[h] * sa[h];
      cr[h] = r;
      sb[h] += iter_w * r;
      any |= (r > 0.0f);
    }
    if (!any) continue;
    cfr(node.children[a], p, depth + 1, iter, total_iters, cr, cv);
    for (int h = 0; h < m; ++h) v_out[h] += cv[h];
  }
}

float RiverSolution::prob_active(int n, int a, int idx) const {
  const auto& node = nodes_[n];
  if (idx < 0 || strat_sum_.empty()) {
    const int passive = node.actions[0].kind == Action::Fold ? 1 : 0;
    return a == passive ? 1.0f : 0.0f;
  }
  const size_t na = node.actions.size();
  const size_t m = num_active_;
  const float* s = &strat_sum_[node.offset];
  double sum = 0;
  for (size_t i = 0; i < na; ++i) sum += s[i * m + idx];
  if (sum > 0) return static_cast<float>(s[a * m + idx] / sum);
  // Unreached combo: passive action (index of check/call).
  const int passive = node.actions[0].kind == Action::Fold ? 1 : 0;
  return a == passive ? 1.0f : 0.0f;
}

float RiverSolution::prob(int n, int a, int combo) const {
  return prob_active(n, a, combo_to_active_[combo]);
}

RiverSolution::Vec RiverSolution::best_response(int n, int p, const Vec& opp_reach) const {
  const auto& node = nodes_[n];
  const int m = static_cast<int>(num_active_);
  if (node.player < 0) {
    std::vector<float> reach(opp_reach.begin(), opp_reach.end()), out(m);
    terminal(n, p, reach.data(), out.data());
    return Vec(out.begin(), out.end());
  }
  const size_t na = node.actions.size();
  Vec v(m, 0.0);
  if (node.player == p) {
    for (int h = 0; h < m; ++h) v[h] = -1e300;
    for (size_t a = 0; a < na; ++a) {
      const Vec cv = best_response(node.children[a], p, opp_reach);
      for (int h = 0; h < m; ++h) v[h] = std::max(v[h], cv[h]);
    }
    return v;
  }
  Vec reach(m, 0.0);
  for (size_t a = 0; a < na; ++a) {
    for (int h = 0; h < m; ++h) reach[h] = opp_reach[h] * prob_active(n, static_cast<int>(a), h);
    const Vec cv = best_response(node.children[a], p, reach);
    for (int h = 0; h < m; ++h) v[h] += cv[h];
  }
  return v;
}

double RiverSolution::exploitability() const {
  if (num_active_ == 0) return 0.0;
  const int m = static_cast<int>(num_active_);
  Blockers b;
  for (int k = 0; k < m; ++k) b.add(active_c0_[k], active_c1_[k], compact_range_[1][k]);
  double pairs = 0;
  for (int k = 0; k < m; ++k)
    pairs += compact_range_[0][k] * b.compatible(active_c0_[k], active_c1_[k], compact_range_[1][k]);
  if (pairs <= 0) return 0;
  double gain = 0;
  for (int p = 0; p < 2; ++p) {
    const Vec opp(compact_range_[1 - p].begin(), compact_range_[1 - p].end());
    const Vec v = best_response(0, p, opp);
    for (int k = 0; k < m; ++k) gain += compact_range_[p][k] * v[k];
  }
  return gain / 2 / pairs;
}

std::vector<RiverActionStats> RiverSolution::action_stats(int node, int combo, int big_blind) const {
  const auto& nd = nodes_[node];
  std::vector<RiverActionStats> out;
  if (nd.player < 0 || num_active_ == 0 || big_blind <= 0) return out;

  const int p = nd.player;
  const int idx = combo_to_active_[combo];
  const int m = static_cast<int>(num_active_);
  if (idx < 0) return out;

  // Compute opponent reach at `node` by walking from root (0) to `node`.
  // Simple DFS to find path from 0 to `node`.
  std::vector<int> path_nodes, path_actions;
  auto find_path = [&](auto& self, int cur) -> bool {
    if (cur == node) return true;
    for (size_t a = 0; a < nodes_[cur].children.size(); ++a) {
      if (self(self, nodes_[cur].children[a])) {
        path_nodes.push_back(cur);
        path_actions.push_back(static_cast<int>(a));
        return true;
      }
    }
    return false;
  };
  find_path(find_path, 0);

  std::vector<double> opp_reach(compact_range_[1 - p].begin(), compact_range_[1 - p].end());
  for (int step = static_cast<int>(path_nodes.size()) - 1; step >= 0; --step) {
    const int pn = path_nodes[step];
    const int pa = path_actions[step];
    if (nodes_[pn].player == 1 - p) {
      for (int h = 0; h < m; ++h) opp_reach[h] *= prob_active(pn, pa, h);
    }
  }

  // Recursive EV and win-rate (fold + showdown) for active combo `idx` under average strategy.
  struct EvalOutcome {
    double ev_chips = 0.0;
    double fold_win_w = 0.0;
    double sd_win_w = 0.0;
    double total_w = 0.0;
  };

  const uint8_t c0 = active_c0_[idx], c1 = active_c1_[idx];
  const uint32_t my_rank = active_rank_[idx];
  const int base_contrib = nd.contrib[p];

  auto eval_subtree = [&](auto& self, int cur, const std::vector<double>& opp_r) -> EvalOutcome {
    const auto& cn = nodes_[cur];
    if (cn.player < 0) {
      EvalOutcome res;
      double compat_sum = 0.0;
      for (int h = 0; h < m; ++h) {
        if (opp_r[h] <= 0.0) continue;
        if (active_c0_[h] == c0 || active_c0_[h] == c1 || active_c1_[h] == c0 || active_c1_[h] == c1)
          continue;
        compat_sum += opp_r[h];
        if (cn.folder >= 0) {
          if (cn.folder != p) res.fold_win_w += opp_r[h];
        } else {
          if (my_rank > active_rank_[h]) res.sd_win_w += opp_r[h];
          else if (my_rank == active_rank_[h]) res.sd_win_w += 0.5 * opp_r[h];
        }
      }
      res.total_w = compat_sum;
      if (compat_sum <= 0.0) return res;
      if (cn.folder >= 0) {
        const double pay = cn.folder == p ? -cn.contrib[p] : cn.contrib[1 - p];
        res.ev_chips = (pay + base_contrib) * compat_sum;
      } else {
        double sd_chips = 0.0;
        for (int h = 0; h < m; ++h) {
          if (opp_r[h] <= 0.0) continue;
          if (active_c0_[h] == c0 || active_c0_[h] == c1 || active_c1_[h] == c0 || active_c1_[h] == c1)
            continue;
          const double pay = my_rank > active_rank_[h]
                                 ? static_cast<double>(cn.contrib[p])
                                 : (my_rank < active_rank_[h] ? -static_cast<double>(cn.contrib[p]) : 0.0);
          sd_chips += (pay + base_contrib) * opp_r[h];
        }
        res.ev_chips = sd_chips;
      }
      return res;
    }

    EvalOutcome tot;
    if (cn.player == p) {
      for (size_t a = 0; a < cn.actions.size(); ++a) {
        const double pr = prob_active(cur, static_cast<int>(a), idx);
        if (pr <= 0.0) continue;
        const EvalOutcome sub = self(self, cn.children[a], opp_r);
        tot.ev_chips += pr * sub.ev_chips;
        tot.fold_win_w += pr * sub.fold_win_w;
        tot.sd_win_w += pr * sub.sd_win_w;
        tot.total_w += pr * sub.total_w;
      }
      return tot;
    }

    std::vector<double> next_r(m, 0.0);
    for (size_t a = 0; a < cn.actions.size(); ++a) {
      for (int h = 0; h < m; ++h) next_r[h] = opp_r[h] * prob_active(cur, static_cast<int>(a), h);
      const EvalOutcome sub = self(self, cn.children[a], next_r);
      tot.ev_chips += sub.ev_chips;
      tot.fold_win_w += sub.fold_win_w;
      tot.sd_win_w += sub.sd_win_w;
      tot.total_w += sub.total_w;
    }
    return tot;
  };

  for (size_t a = 0; a < nd.actions.size(); ++a) {
    RiverActionStats st;
    st.action = nd.actions[a];
    st.prob = prob_active(node, static_cast<int>(a), idx);
    if (st.action.kind == Action::Fold) {
      out.push_back(st);
      continue;
    }
    const EvalOutcome eo = eval_subtree(eval_subtree, nd.children[a], opp_reach);
    if (eo.total_w > 0.0) {
      st.ev_bb = (eo.ev_chips / eo.total_w) / static_cast<double>(big_blind);
      st.fold_eq_pct = (eo.fold_win_w / eo.total_w) * 100.0;
      st.showdown_eq_pct = (eo.sd_win_w / eo.total_w) * 100.0;
      st.win_pct = st.fold_eq_pct + st.showdown_eq_pct;
    }
    out.push_back(st);
  }
  return out;
}

std::vector<RiverChildSummary> RiverSolution::child_summaries(int node) const {
  const auto& nd = nodes_[node];
  std::vector<RiverChildSummary> out;
  if (nd.player < 0 || num_active_ == 0) return out;
  const int opp = 1 - nd.player;
  const int m = static_cast<int>(num_active_);

  for (size_t a = 0; a < nd.actions.size(); ++a) {
    if (nd.actions[a].kind == Action::Fold) continue;
    const int ch = nd.children[a];
    if (nodes_[ch].player < 0) continue;
    RiverChildSummary cs;
    cs.branch = nd.actions[a];
    double w_sum = 0.0;
    std::vector<double> act_w(nodes_[ch].actions.size(), 0.0);
    for (int h = 0; h < m; ++h) {
      const double w = compact_range_[opp][h];
      if (w <= 0.0) continue;
      w_sum += w;
      for (size_t ca = 0; ca < nodes_[ch].actions.size(); ++ca) {
        act_w[ca] += w * prob_active(ch, static_cast<int>(ca), h);
      }
    }
    for (size_t ca = 0; ca < nodes_[ch].actions.size(); ++ca) {
      const float freq = w_sum > 0.0 ? static_cast<float>(act_w[ca] / w_sum) : 0.0f;
      cs.responses.emplace_back(nodes_[ch].actions[ca], freq);
    }
    out.push_back(std::move(cs));
  }
  return out;
}

}  // namespace pk
