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

}  // namespace

RiverSolution RiverSolution::solve(const HandState& root, const Card board[5], const Range& ranges,
                                   const std::vector<Action>& path, const RiverSolverConfig& cfg) {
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
  s.sigma_.assign(total, 0.0f);
  s.val_.assign(s.nodes_.size(), std::vector<float>(m, 0.0f));
  s.reach_.assign(s.nodes_.size(), std::vector<float>(m, 0.0f));

  for (int t = 1; t <= cfg.iterations; ++t) {
    const double ta = std::pow(t, 1.5);
    const float pos_w = static_cast<float>(ta / (ta + 1)), neg_w = 0.5f,
                strat_w = static_cast<float>(std::pow(static_cast<double>(t) / (t + 1), 2));
    for (int p = 0; p < 2; ++p) s.cfr(0, p, s.compact_range_[1 - p].data(), pos_w, neg_w, strat_w);
  }
  // Playing needs only the average strategy; drop the rest (cached solutions add up).
  for (auto* v : {&s.regret_, &s.sigma_}) std::vector<float>().swap(*v);
  std::vector<std::vector<float>>().swap(s.val_);
  std::vector<std::vector<float>>().swap(s.reach_);
  return s;
}

void RiverSolution::build(const HandState& st, int raises, const std::vector<Action>& path, size_t depth,
                          bool on_path, const RiverSolverConfig& cfg) {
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
  for (int h = 0; h < m; ++h) sum[h] = 0;
  for (size_t a = 0; a < na; ++a)
    for (int h = 0; h < m; ++h) sum[h] += std::max(0.0f, r[a * m + h]);
  const float uniform = 1.0f / static_cast<float>(na);
  for (size_t a = 0; a < na; ++a)
    for (int h = 0; h < m; ++h)
      out[a * m + h] = sum[h] > 0 ? std::max(0.0f, r[a * m + h]) / sum[h] : uniform;
}

void RiverSolution::terminal(int n, int p, const float* opp_reach, float* v) const {
  const auto& node = nodes_[n];
  const int m = static_cast<int>(num_active_);
  std::fill(v, v + m, 0.0f);
  bool any_reach = false;
  for (int k = 0; k < m; ++k) {
    if (opp_reach[k] > 0.0f) {
      any_reach = true;
      break;
    }
  }
  if (!any_reach) return;
  if (node.folder >= 0) {
    Blockers b;
    for (int k = 0; k < m; ++k) b.add(active_c0_[k], active_c1_[k], opp_reach[k]);
    const double pay = node.folder == p ? -node.contrib[p] : node.contrib[1 - p];
    for (int k = 0; k < m; ++k)
      v[k] = static_cast<float>(pay * b.compatible(active_c0_[k], active_c1_[k], opp_reach[k]));
    return;
  }
  // Showdown: contributions are equal. Single-pass sweep using below/tied/total_all.
  const double pay = node.contrib[p];
  Blockers total_all;
  for (int i = 0; i < m; ++i) {
    if (opp_reach[i] > 0.0f) total_all.add(active_c0_[i], active_c1_[i], opp_reach[i]);
  }
  Blockers below;
  for (int i = 0; i < m;) {
    int j = i;
    while (j < m && active_rank_[j] == active_rank_[i]) ++j;
    Blockers tied;
    for (int q = i; q < j; ++q) {
      if (opp_reach[q] > 0.0f) tied.add(active_c0_[q], active_c1_[q], opp_reach[q]);
    }
    for (int q = i; q < j; ++q) {
      const uint8_t c0 = active_c0_[q], c1 = active_c1_[q];
      const double w_below = below.compatible(c0, c1, 0);
      const double w_tied = tied.compatible(c0, c1, opp_reach[q]);
      const double w_total = total_all.compatible(c0, c1, opp_reach[q]);
      v[q] += static_cast<float>(pay * (2.0 * w_below + w_tied - w_total));
    }
    for (int q = i; q < j; ++q) {
      if (opp_reach[q] > 0.0f) below.add(active_c0_[q], active_c1_[q], opp_reach[q]);
    }
    i = j;
  }
}

void RiverSolution::cfr(int n, int p, const float* opp_reach, float pos_w, float neg_w, float strat_w) {
  const auto& node = nodes_[n];
  float* v = val_[n].data();
  if (node.player < 0) return terminal(n, p, opp_reach, v);
  const size_t na = node.actions.size();
  const int m = static_cast<int>(num_active_);
  float* sigma = &sigma_[node.offset];
  current_strategy(n, sigma);
  std::fill(v, v + m, 0.0f);
  const int nchild = static_cast<int>(na);
  if (node.player == p) {
    for (int a = 0; a < nchild; ++a) cfr(node.children[a], p, opp_reach, pos_w, neg_w, strat_w);
    for (size_t a = 0; a < na; ++a) {
      const float* cv = val_[node.children[a]].data();
      const float* sa = sigma + a * m;
      for (int h = 0; h < m; ++h) v[h] += sa[h] * cv[h];
    }
    float* r = &regret_[node.offset];
    for (size_t a = 0; a < na; ++a) {
      const float* cv = val_[node.children[a]].data();
      float* ra = r + a * m;
      for (int h = 0; h < m; ++h) {
        const float x = ra[h] + cv[h] - v[h];
        ra[h] = x * (x > 0 ? pos_w : neg_w);
      }
    }
    return;
  }
  float* ss = &strat_sum_[node.offset];
  for (size_t a = 0; a < na; ++a) {  // each child's opponent reach lives in its own slot
    const float* sa = sigma + a * m;
    float* sb = ss + a * m;
    float* reach = reach_[node.children[a]].data();
    for (int h = 0; h < m; ++h) {
      reach[h] = opp_reach[h] * sa[h];
      sb[h] = (sb[h] + reach[h]) * strat_w;
    }
  }
  for (int a = 0; a < nchild; ++a)
    cfr(node.children[a], p, reach_[node.children[a]].data(), pos_w, neg_w, strat_w);
  for (size_t a = 0; a < na; ++a) {
    const float* cv = val_[node.children[a]].data();
    for (int h = 0; h < m; ++h) v[h] += cv[h];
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
