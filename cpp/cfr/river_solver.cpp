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
  if (node.folder >= 0) {
    Blockers b;
    for (int k = 0; k < m; ++k) b.add(active_c0_[k], active_c1_[k], opp_reach[k]);
    const double pay = node.folder == p ? -node.contrib[p] : node.contrib[1 - p];
    for (int k = 0; k < m; ++k)
      v[k] = static_cast<float>(pay * b.compatible(active_c0_[k], active_c1_[k], opp_reach[k]));
    return;
  }
  // Showdown: contributions are equal. Sweep groups of equal rank upward (weaker sums),
  // then downward (stronger sums).
  const double pay = node.contrib[p];
  Blockers below;
  for (int i = 0; i < m;) {
    int j = i;
    while (j < m && active_rank_[j] == active_rank_[i]) ++j;
    for (int q = i; q < j; ++q)
      v[q] += static_cast<float>(pay * below.compatible(active_c0_[q], active_c1_[q], 0));
    for (int q = i; q < j; ++q) below.add(active_c0_[q], active_c1_[q], opp_reach[q]);
    i = j;
  }
  Blockers above;
  for (int i = m; i > 0;) {
    int j = i;
    while (j > 0 && active_rank_[j - 1] == active_rank_[i - 1]) --j;
    for (int q = j; q < i; ++q)
      v[q] -= static_cast<float>(pay * above.compatible(active_c0_[q], active_c1_[q], 0));
    for (int q = j; q < i; ++q) above.add(active_c0_[q], active_c1_[q], opp_reach[q]);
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

}  // namespace pk
