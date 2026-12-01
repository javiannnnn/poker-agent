#include "cfr/turn_solver.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

#include "cfr/betting.h"
#include "engine/eval.h"

namespace pk {
namespace {

bool same_action(const Action& a, const Action& b) {
  return a.kind == b.kind && (a.kind != Action::Bet || a.to == b.to);
}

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

TurnSolution TurnSolution::solve(const HandState& root, const Card board[4], const Range& ranges,
                                 const std::vector<Action>& path, const BlueprintPolicy& bp,
                                 const TurnSolverConfig& cfg) {
  if (root.street() != 2 || root.is_terminal())
    throw std::invalid_argument("root must be a live turn state");
  for (const auto& r : ranges)
    if (r.size() != kNumCombos) throw std::invalid_argument("range must have 1326 weights");

  TurnSolution s;
  s.combo_to_active_.fill(-1);

  CardMask used = 0;
  for (int i = 0; i < 4; ++i) used |= card_bit(board[i]);
  std::vector<int> active;
  active.reserve(kNumCombos);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    if (ranges[0][k] <= 0.0f && ranges[1][k] <= 0.0f) continue;
    active.push_back(k);
  }

  const size_t m = active.size();
  s.num_active_ = m;
  s.active_c0_.resize(m);
  s.active_c1_.resize(m);
  s.compact_range_[0].resize(m);
  s.compact_range_[1].resize(m);
  for (size_t idx = 0; idx < m; ++idx) {
    const int k = active[idx];
    const Combo& c = combos()[k];
    s.combo_to_active_[k] = static_cast<int16_t>(idx);
    s.active_c0_[idx] = c.c[0];
    s.active_c1_[idx] = c.c[1];
    s.compact_range_[0][idx] = ranges[0][k];
    s.compact_range_[1][idx] = ranges[1][k];
  }

  int raises = 0;
  {
    const std::string as = root.action_string();
    const size_t slash = as.rfind('/');
    for (size_t i = (slash == std::string::npos ? 0 : slash); i < as.size(); ++i)
      raises += (as[i] == 'b');
  }
  s.build(root, raises, path, 0, true, bp, cfg);
  if (m == 0) return s;

  // Precompute hand ranks and blueprint river buckets for all 48 possible river cards.
  for (int c = 0; c < kNumCards; ++c) {
    if (used & card_bit(static_cast<Card>(c))) continue;
    RiverCardData rd;
    rd.card = static_cast<Card>(c);
    rd.clashes.assign(m, 0);
    rd.rank.assign(m, 0);
    rd.bucket.assign(m, 0);
    rd.order.reserve(m);
    const Card board5[5] = {board[0], board[1], board[2], board[3], rd.card};
    const BoardEvalState bs = BoardEvalState::from_board(board5);
    for (size_t idx = 0; idx < m; ++idx) {
      const Card c0 = s.active_c0_[idx], c1 = s.active_c1_[idx];
      if (c0 == rd.card || c1 == rd.card) {
        rd.clashes[idx] = 1;
        continue;
      }
      rd.rank[idx] = bs.eval_with(c0, c1);
      const Card hole[2] = {c0, c1};
      rd.bucket[idx] = bp.river_bucket(hole, board5);
      rd.order.push_back(static_cast<int>(idx));
    }
    std::sort(rd.order.begin(), rd.order.end(),
              [&](int a, int b) { return rd.rank[a] < rd.rank[b]; });
    s.river_cards_.push_back(std::move(rd));
  }

  size_t total = 0;
  for (auto& n : s.nodes_) n.offset = total, total += n.actions.size() * m;
  s.regret_.assign(total, 0.0f);
  s.strat_sum_.assign(total, 0.0f);
  s.sigma_.assign(total, 0.0f);
  s.val_.assign(s.nodes_.size(), std::vector<float>(m, 0.0f));
  s.reach_.assign(s.nodes_.size(), std::vector<float>(m, 0.0f));
  size_t max_sub_nodes = 1, max_sub_actions = 1;
  uint16_t max_bucket = 0;
  for (const auto& rd : s.river_cards_)
    for (size_t idx = 0; idx < m; ++idx)
      if (!rd.clashes[idx]) max_bucket = std::max(max_bucket, rd.bucket[idx]);

  std::unordered_map<uint32_t, int> bp_to_local;
  std::vector<uint32_t> local_bp_nodes;
  for (auto& nd : s.nodes_) {
    max_sub_nodes = std::max(max_sub_nodes, nd.river_sub.size());
    nd.river_sub_bp_idx.assign(nd.river_sub.size(), -1);
    for (size_t si = 0; si < nd.river_sub.size(); ++si) {
      const auto& sn = nd.river_sub[si];
      max_sub_actions = std::max(max_sub_actions, sn.children.size());
      if (sn.player >= 0) {
        auto [it, inserted] = bp_to_local.emplace(sn.bp_node, static_cast<int>(local_bp_nodes.size()));
        if (inserted) local_bp_nodes.push_back(sn.bp_node);
        nd.river_sub_bp_idx[si] = it->second;
      }
    }
  }

  s.bp_bucket_stride_ = 0;
  s.bp_action_stride_ = max_sub_actions;
  if (!local_bp_nodes.empty()) {
    std::vector<uint8_t> seen_bucket(static_cast<size_t>(max_bucket) + 1, 0);
    for (const auto& rd : s.river_cards_)
      for (size_t idx = 0; idx < m; ++idx)
        if (!rd.clashes[idx]) seen_bucket[rd.bucket[idx]] = 1;
    std::vector<uint16_t> bucket_to_local(seen_bucket.size(), 0);
    for (size_t b = 0; b < seen_bucket.size(); ++b) {
      if (!seen_bucket[b]) continue;
      bucket_to_local[b] = static_cast<uint16_t>(s.local_buckets_.size());
      s.local_buckets_.push_back(static_cast<uint16_t>(b));
    }
    for (auto& rd : s.river_cards_)
      for (size_t idx = 0; idx < m; ++idx)
        if (!rd.clashes[idx]) rd.bucket[idx] = bucket_to_local[rd.bucket[idx]];
    s.bp_ = &bp;
    s.local_bp_nodes_ = std::move(local_bp_nodes);
    s.bp_bucket_stride_ = s.local_buckets_.size();
    if (s.bp_bucket_stride_ > 0) {
      s.bp_strat_.assign(s.local_bp_nodes_.size() * s.bp_bucket_stride_ * s.bp_action_stride_, 0.0f);
      s.bp_node_loaded_.assign(s.local_bp_nodes_.size(), 0);
    }
  }

  s.tmp_sum_.assign(m, 0.0f);
  s.tmp_masked_reach_.assign(m, 0.0f);
  s.tmp_leaf_v_.assign(m, 0.0f);
  s.sub_val_.assign(max_sub_nodes, std::vector<float>(m, 0.0f));
  s.sub_reach_.assign(max_sub_nodes, std::vector<float>(m, 0.0f));

  const int R = static_cast<int>(s.river_cards_.size());
  const int sample_n = (cfg.river_samples <= 0 || cfg.river_samples >= R) ? R : cfg.river_samples;
  std::vector<int> river_idxs(sample_n);

  for (int t = 1; t <= cfg.iterations; ++t) {
    if (sample_n == R) {
      std::iota(river_idxs.begin(), river_idxs.end(), 0);
    } else {
      for (int i = 0; i < sample_n; ++i)
        river_idxs[i] = ((t - 1) * sample_n + i) % R;
    }
    const double ta = std::pow(t, 1.5);
    const float pos_w = static_cast<float>(ta / (ta + 1));
    const float neg_w = 0.5f;
    const float strat_w = static_cast<float>(std::pow(static_cast<double>(t) / (t + 1), 2));
    for (int p = 0; p < 2; ++p)
      s.cfr(0, p, s.compact_range_[1 - p].data(), river_idxs, pos_w, neg_w, strat_w);
  }

  for (auto* v : {&s.regret_, &s.sigma_, &s.tmp_sum_, &s.tmp_masked_reach_, &s.tmp_leaf_v_, &s.bp_strat_})
    std::vector<float>().swap(*v);
  for (auto* v : {&s.val_, &s.reach_, &s.sub_val_, &s.sub_reach_})
    std::vector<std::vector<float>>().swap(*v);
  std::vector<RiverCardData>().swap(s.river_cards_);
  std::vector<uint32_t>().swap(s.local_bp_nodes_);
  std::vector<uint16_t>().swap(s.local_buckets_);
  std::vector<uint8_t>().swap(s.bp_node_loaded_);
  s.bp_ = nullptr;
  return s;
}

void TurnSolution::ensure_bp_node(int li) const {
  if (bp_node_loaded_[li]) return;
  const uint32_t bpn = local_bp_nodes_[li];
  for (size_t ub = 0; ub < bp_bucket_stride_; ++ub) {
    float* dst = &bp_strat_[(static_cast<size_t>(li) * bp_bucket_stride_ + ub) * bp_action_stride_];
    bp_->average_strategy_into(bpn, local_buckets_[ub], dst);
  }
  bp_node_loaded_[li] = 1;
}

void TurnSolution::build(const HandState& st, int raises, const std::vector<Action>& path,
                         size_t depth, bool on_path, const BlueprintPolicy& bp,
                         const TurnSolverConfig& cfg) {
  const int id = static_cast<int>(nodes_.size());
  nodes_.emplace_back();
  nodes_[id].contrib[0] = st.committed(Seat::BigBlind);
  nodes_[id].contrib[1] = st.committed(Seat::SmallBlind);
  if (st.is_terminal()) {
    if (st.ended_by_fold())
      nodes_[id].folder = st.committed(Seat::BigBlind) < st.committed(Seat::SmallBlind) ? 0 : 1;
    return;
  }
  if (st.street() == 3) {
    nodes_[id].is_river_leaf = true;
    nodes_[id].river_sub = bp.river_subtree(st);
    return;
  }
  nodes_[id].player = static_cast<int>(st.to_act());

  std::vector<Action> acts;
  const LegalActions la = st.legal();
  if (la.fold) acts.push_back({Action::Fold});
  acts.push_back(la.check ? Action{Action::Check} : Action{Action::Call});
  if (la.bet) {
    std::vector<int> sizes;
    if (raises < cfg.max_raises)
      for (double f : (raises == 0 ? cfg.first_bet : cfg.raise))
        sizes.push_back(bet_to_for_fraction(st, f));
    sizes.push_back(la.max_to);
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    for (int to : sizes) acts.push_back({Action::Bet, to});
  }
  const bool forced = on_path && depth < path.size();
  if (forced && std::none_of(acts.begin(), acts.end(),
                             [&](const Action& a) { return same_action(a, path[depth]); })) {
    if (!HandState(st).apply(path[depth]))
      throw std::invalid_argument("illegal action on turn path");
    acts.push_back(path[depth]);
    has_off_tree_ = true;
  }
  nodes_[id].actions = acts;
  for (const Action& a : acts) {
    HandState next = st;
    next.apply(a);
    const int child = static_cast<int>(nodes_.size());
    nodes_[id].children.push_back(child);
    build(next, raises + (a.kind == Action::Bet), path, depth + 1,
          forced && same_action(a, path[depth]), bp, cfg);
  }
}

int TurnSolution::find(const std::vector<Action>& actions) const {
  int n = 0;
  for (const Action& a : actions) {
    const auto& node = nodes_[n];
    if (node.player < 0) return -1;
    int match = -1;
    for (size_t i = 0; i < node.actions.size(); ++i)
      if (same_action(node.actions[i], a)) match = static_cast<int>(i);
    if (match < 0) return -1;
    n = node.children[match];
  }
  return n;
}

float TurnSolution::prob(int node, int action, int combo) const {
  const auto& nd = nodes_[node];
  const int idx = combo_to_active_[combo];
  const size_t na = nd.actions.size();
  if (idx < 0) {
    for (size_t i = 0; i < na; ++i)
      if (nd.actions[i].kind == Action::Check || nd.actions[i].kind == Action::Call)
        return static_cast<size_t>(action) == i ? 1.0f : 0.0f;
    return 1.0f / static_cast<float>(na);
  }
  double sum = 0.0;
  for (size_t a = 0; a < na; ++a)
    sum += strat_sum_[nd.offset + a * num_active_ + static_cast<size_t>(idx)];
  if (sum > 0.0)
    return static_cast<float>(
        strat_sum_[nd.offset + static_cast<size_t>(action) * num_active_ + static_cast<size_t>(idx)] /
        sum);
  for (size_t i = 0; i < na; ++i)
    if (nd.actions[i].kind == Action::Check || nd.actions[i].kind == Action::Call)
      return static_cast<size_t>(action) == i ? 1.0f : 0.0f;
  return 1.0f / static_cast<float>(na);
}

void TurnSolution::current_strategy(int n, float* out) const {
  const auto& node = nodes_[n];
  const size_t na = node.actions.size();
  const int m = static_cast<int>(num_active_);
  const float* r = &regret_[node.offset];
  float* sum = tmp_sum_.data();
  std::fill(sum, sum + m, 0.0f);
  for (size_t a = 0; a < na; ++a)
    for (int h = 0; h < m; ++h) sum[h] += std::max(0.0f, r[a * m + h]);
  const float uniform = 1.0f / static_cast<float>(na);
  for (size_t a = 0; a < na; ++a)
    for (int h = 0; h < m; ++h)
      out[a * m + h] = sum[h] > 0 ? std::max(0.0f, r[a * m + h]) / sum[h] : uniform;
}

void TurnSolution::eval_showdown_on_river(int ri, double pay, const float* opp_reach,
                                          float* out) const {
  const RiverCardData& rd = river_cards_[ri];
  const auto& order = rd.order;
  const int ord_n = static_cast<int>(order.size());
  Blockers total_all;
  for (int i = 0; i < ord_n; ++i) {
    const int idx = order[i];
    if (opp_reach[idx] > 0.0f) total_all.add(active_c0_[idx], active_c1_[idx], opp_reach[idx]);
  }
  Blockers below;
  for (int i = 0; i < ord_n;) {
    int j = i;
    const uint32_t rk = rd.rank[order[i]];
    while (j < ord_n && rd.rank[order[j]] == rk) ++j;
    Blockers tied;
    for (int q = i; q < j; ++q) {
      const int idx = order[q];
      if (opp_reach[idx] > 0.0f) tied.add(active_c0_[idx], active_c1_[idx], opp_reach[idx]);
    }
    for (int q = i; q < j; ++q) {
      const int idx = order[q];
      const uint8_t c0 = active_c0_[idx], c1 = active_c1_[idx];
      const double w_below = below.compatible(c0, c1, 0);
      const double w_tied = tied.compatible(c0, c1, opp_reach[idx]);
      const double w_total = total_all.compatible(c0, c1, opp_reach[idx]);
      out[idx] += static_cast<float>(pay * (2.0 * w_below + w_tied - w_total));
    }
    for (int q = i; q < j; ++q) {
      const int idx = order[q];
      if (opp_reach[idx] > 0.0f) below.add(active_c0_[idx], active_c1_[idx], opp_reach[idx]);
    }
    i = j;
  }
}

void TurnSolution::eval_river_subtree(const std::vector<BlueprintRiverNode>& sub,
                                      const std::vector<int>& sub_bp_idx, int sn, int p, int ri,
                                      const float* opp_reach, float* out) const {
  const int m = static_cast<int>(num_active_);
  const RiverCardData& rd = river_cards_[ri];
  const BlueprintRiverNode& node = sub[sn];
  std::fill(out, out + m, 0.0f);

  if (node.player < 0) {
    if (node.folder >= 0) {
      Blockers b;
      for (int k = 0; k < m; ++k) {
        if (!rd.clashes[k]) b.add(active_c0_[k], active_c1_[k], opp_reach[k]);
      }
      const double pay = node.folder == p ? -node.contrib[p] : node.contrib[1 - p];
      for (int k = 0; k < m; ++k) {
        if (!rd.clashes[k])
          out[k] = static_cast<float>(pay * b.compatible(active_c0_[k], active_c1_[k], opp_reach[k]));
      }
      return;
    }
    eval_showdown_on_river(ri, node.contrib[p], opp_reach, out);
    return;
  }

  const int na = static_cast<int>(node.children.size());
  const int bp_idx = sub_bp_idx[sn];
  ensure_bp_node(bp_idx);
  const size_t bp_base = static_cast<size_t>(bp_idx) * bp_bucket_stride_;
  if (node.player == p) {
    uint64_t hero_mask = 0;
    for (int k = 0; k < m; ++k) {
      if (rd.clashes[k]) continue;
      const float* probs = &bp_strat_[(bp_base + rd.bucket[k]) * bp_action_stride_];
      for (int a = 0; a < na; ++a) {
        if (probs[a] > 0.0f && a < 64) hero_mask |= (1ULL << a);
      }
    }
    for (int a = 0; a < na; ++a) {
      if (a < 64 && !(hero_mask & (1ULL << a))) continue;
      const int ch = node.children[a];
      eval_river_subtree(sub, sub_bp_idx, ch, p, ri, opp_reach, sub_val_[ch].data());
    }
    for (int k = 0; k < m; ++k) {
      if (rd.clashes[k]) continue;
      const float* probs = &bp_strat_[(bp_base + rd.bucket[k]) * bp_action_stride_];
      double acc = 0.0;
      for (int a = 0; a < na; ++a) {
        if (probs[a] > 0.0f) acc += probs[a] * sub_val_[node.children[a]][k];
      }
      out[k] = static_cast<float>(acc);
    }
    return;
  }

  // Opponent node: split opp_reach by blueprint strategy and skip zero-reach branches.
  for (int a = 0; a < na; ++a) {
    float* cr = sub_reach_[node.children[a]].data();
    std::fill(cr, cr + m, 0.0f);
  }
  uint64_t active_mask = 0;
  for (int k = 0; k < m; ++k) {
    if (rd.clashes[k] || opp_reach[k] <= 0.0f) continue;
    const float* probs = &bp_strat_[(bp_base + rd.bucket[k]) * bp_action_stride_];
    for (int a = 0; a < na; ++a) {
      const float w = opp_reach[k] * probs[a];
      if (w > 0.0f) {
        sub_reach_[node.children[a]][k] = w;
        if (a < 64) active_mask |= (1ULL << a);
      }
    }
  }
  for (int a = 0; a < na; ++a) {
    if (a < 64 && !(active_mask & (1ULL << a))) continue;
    const int ch = node.children[a];
    eval_river_subtree(sub, sub_bp_idx, ch, p, ri, sub_reach_[ch].data(), sub_val_[ch].data());
    const float* cv = sub_val_[ch].data();
    for (int k = 0; k < m; ++k) out[k] += cv[k];
  }
}

void TurnSolution::terminal_or_leaf(int n, int p, const float* opp_reach,
                                    const std::vector<int>& river_idxs, float* v) const {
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

  // Either turn all-in showdown or river leaf: average over sampled river cards.
  // For any compatible (h_p, h_opp) pair, 44 of the 48 remaining cards are valid river cards.
  const double scale =
      static_cast<double>(river_cards_.size()) / (static_cast<double>(river_idxs.size()) * 44.0);
  float* masked_reach = tmp_masked_reach_.data();
  float* tmp_v = tmp_leaf_v_.data();
  for (int ri : river_idxs) {
    const RiverCardData& rd = river_cards_[ri];
    bool river_any = false;
    for (int k = 0; k < m; ++k) {
      const float r = rd.clashes[k] ? 0.0f : opp_reach[k];
      masked_reach[k] = r;
      river_any |= (r > 0.0f);
    }
    if (!river_any) continue;
    if (node.is_river_leaf) {
      eval_river_subtree(node.river_sub, node.river_sub_bp_idx, 0, p, ri, masked_reach, tmp_v);
    } else {
      std::fill(tmp_v, tmp_v + m, 0.0f);
      eval_showdown_on_river(ri, node.contrib[p], masked_reach, tmp_v);
    }
    for (int k = 0; k < m; ++k)
      if (!rd.clashes[k]) v[k] += static_cast<float>(tmp_v[k] * scale);
  }
}

void TurnSolution::cfr(int n, int p, const float* opp_reach, const std::vector<int>& river_idxs,
                       float pos_w, float neg_w, float strat_w) {
  const auto& node = nodes_[n];
  float* v = val_[n].data();
  if (node.player < 0)
    return terminal_or_leaf(n, p, opp_reach, river_idxs, v);

  const size_t na = node.actions.size();
  const int m = static_cast<int>(num_active_);
  float* sigma = &sigma_[node.offset];
  current_strategy(n, sigma);
  std::fill(v, v + m, 0.0f);
  const int nchild = static_cast<int>(na);

  if (node.player == p) {
    for (int a = 0; a < nchild; ++a)
      cfr(node.children[a], p, opp_reach, river_idxs, pos_w, neg_w, strat_w);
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
  for (size_t a = 0; a < na; ++a) {
    const float* sa = sigma + a * m;
    float* sb = ss + a * m;
    float* cr = reach_[node.children[a]].data();
    for (int h = 0; h < m; ++h) {
      cr[h] = opp_reach[h] * sa[h];
      sb[h] += strat_w * cr[h];
    }
    cfr(node.children[a], p, cr, river_idxs, pos_w, neg_w, strat_w);
    const float* cv = val_[node.children[a]].data();
    for (int h = 0; h < m; ++h) v[h] += cv[h];
  }
}

}  // namespace pk
