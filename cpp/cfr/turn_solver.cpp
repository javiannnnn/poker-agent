#include "cfr/turn_solver.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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

void TurnBoardCache::ensure_built(const Card board[4], const BlueprintPolicy& bp) const {
  if (built_.load(std::memory_order_acquire)) return;
  std::lock_guard<std::mutex> lock(mu_);
  if (built_.load(std::memory_order_relaxed)) return;
  for (int i = 0; i < 4; ++i) board_[i] = board[i];
  abs_id_ = bp.abstraction_identity();
  CardMask used4 = 0;
  for (int i = 0; i < 4; ++i) used4 |= card_bit(board[i]);
  cards_.clear();
  cards_.reserve(48);
  for (int c = 0; c < kNumCards; ++c) {
    if (used4 & card_bit(static_cast<Card>(c))) continue;
    CardEntry ce;
    ce.card = static_cast<Card>(c);
    const Card board5[5] = {board[0], board[1], board[2], board[3], ce.card};
    const BoardEvalState bs = BoardEvalState::from_board(board5);
    const CardMask used5 = used4 | card_bit(ce.card);
    ce.full_order.reserve(kNumCombos);
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& cb = combos()[k];
      if (used5 & (card_bit(cb.c[0]) | card_bit(cb.c[1]))) continue;
      ce.rank[k] = bs.eval_with(cb.c[0], cb.c[1]);
      ce.bucket[k] = bp.river_bucket_unchecked(cb.c, board5);
      ce.full_order.push_back(k);
    }
    std::sort(ce.full_order.begin(), ce.full_order.end(),
              [&](int a, int b) { return ce.rank[a] < ce.rank[b]; });
    cards_.push_back(std::move(ce));
  }
  built_.store(true, std::memory_order_release);
}

bool TurnBoardCache::matches(const Card board[4], const void* abs_id) const {
  if (!built_.load(std::memory_order_acquire) || abs_id_ != abs_id) return false;
  return board_[0] == board[0] && board_[1] == board[1] && board_[2] == board[2] &&
         board_[3] == board[3];
}

TurnSolution TurnSolution::solve(const HandState& root, const Card board[4], const Range& ranges,
                                 const std::vector<Action>& path, const BlueprintPolicy& bp,
                                 const TurnSolverConfig& cfg, const TurnBoardCache* board_cache,
                                 const std::vector<float>* opp_alt_values, int gadget_player) {
  return solve_impl(root, board, ranges, path, bp, cfg, board_cache, false, opp_alt_values,
                    gadget_player);
}

TurnSolution TurnSolution::solve_impl(const HandState& root, const Card board[4],
                                      const Range& ranges, const std::vector<Action>& path,
                                      const BlueprintPolicy& bp, const TurnSolverConfig& cfg,
                                      const TurnBoardCache* board_cache, bool keep_scratch,
                                      const std::vector<float>* opp_alt_values, int gadget_player) {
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
  s.num_cont_ = cfg.multi_continuation ? 4 : 1;
  s.cont_bias_ = cfg.cont_bias;
  s.active_combos_ = active;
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
  if (board_cache) board_cache->ensure_built(board, bp);
  if (board_cache && board_cache->matches(board, bp.abstraction_identity())) {
    s.river_cards_.reserve(board_cache->cards_.size());
    for (const auto& ce : board_cache->cards_) {
      RiverCardData rd;
      rd.card = ce.card;
      rd.clashes.assign(m, 1);
      rd.rank.assign(m, 0);
      rd.bucket.assign(m, 0);
      rd.order.reserve(m);
      for (int k : ce.full_order) {
        const int idx = s.combo_to_active_[k];
        if (idx < 0) continue;
        rd.clashes[idx] = 0;
        rd.rank[idx] = ce.rank[k];
        rd.bucket[idx] = ce.bucket[k];
        rd.order.push_back(idx);
      }
      rd.ord_c0.resize(rd.order.size());
      rd.ord_c1.resize(rd.order.size());
      for (size_t q = 0; q < rd.order.size(); ++q) {
        const int idx = rd.order[q];
        rd.ord_c0[q] = s.active_c0_[idx];
        rd.ord_c1[q] = s.active_c1_[idx];
      }
      for (size_t i = 0; i < rd.order.size();) {
        rd.rank_groups.push_back(static_cast<int>(i));
        const uint32_t rk = rd.rank[rd.order[i]];
        while (i < rd.order.size() && rd.rank[rd.order[i]] == rk) ++i;
      }
      rd.rank_groups.push_back(static_cast<int>(rd.order.size()));
      s.river_cards_.push_back(std::move(rd));
    }
  } else {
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
        rd.bucket[idx] = bp.river_bucket_unchecked(hole, board5);
        rd.order.push_back(static_cast<int>(idx));
      }
      std::sort(rd.order.begin(), rd.order.end(),
                [&](int a, int b) { return rd.rank[a] < rd.rank[b]; });
      rd.ord_c0.resize(rd.order.size());
      rd.ord_c1.resize(rd.order.size());
      for (size_t q = 0; q < rd.order.size(); ++q) {
        const int idx = rd.order[q];
        rd.ord_c0[q] = s.active_c0_[idx];
        rd.ord_c1[q] = s.active_c1_[idx];
      }
      for (size_t i = 0; i < rd.order.size();) {
        rd.rank_groups.push_back(static_cast<int>(i));
        const uint32_t rk = rd.rank[rd.order[i]];
        while (i < rd.order.size() && rd.rank[rd.order[i]] == rk) ++i;
      }
      rd.rank_groups.push_back(static_cast<int>(rd.order.size()));
      s.river_cards_.push_back(std::move(rd));
    }
  }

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
  size_t max_sub_actions = 1;
  uint16_t max_bucket = 0;
  for (const auto& rd : s.river_cards_)
    for (size_t idx = 0; idx < m; ++idx)
      if (!rd.clashes[idx]) max_bucket = std::max(max_bucket, rd.bucket[idx]);

  std::unordered_map<uint32_t, int> bp_to_local;
  std::vector<uint32_t> local_bp_nodes;
  for (auto& nd : s.nodes_) {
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
  int max_card_stride = 0;
  if (s.num_leaves_ > 0) {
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
    for (auto& rd : s.river_cards_) {
      for (size_t idx = 0; idx < m; ++idx)
        if (!rd.clashes[idx]) rd.bucket[idx] = bucket_to_local[rd.bucket[idx]];
      std::vector<int> lb_to_card(s.local_buckets_.size(), -1);
      rd.ord_cbucket.resize(rd.order.size());
      for (size_t q = 0; q < rd.order.size(); ++q) {
        const uint16_t lb = rd.bucket[rd.order[q]];
        int cb = lb_to_card[lb];
        if (cb < 0) {
          cb = static_cast<int>(rd.card_local_buckets.size());
          lb_to_card[lb] = cb;
          rd.card_local_buckets.push_back(lb);
        }
        rd.ord_cbucket[q] = static_cast<uint16_t>(cb);
      }
      max_card_stride =
          std::max(max_card_stride, (static_cast<int>(rd.card_local_buckets.size()) + 7) & ~7);
    }
    s.bp_bucket_stride_ = s.local_buckets_.size();
    if (!local_bp_nodes.empty()) {
      s.bp_ = &bp;
      s.local_bp_nodes_ = std::move(local_bp_nodes);
      if (s.bp_bucket_stride_ > 0) {
        s.bp_strat_.assign(s.local_bp_nodes_.size() * s.bp_bucket_stride_ * s.bp_action_stride_, 0.0f);
        s.bp_node_loaded_.assign(s.local_bp_nodes_.size(), 0);
      }
    }
    s.leaves_.resize(s.num_leaves_);
  }

  if (max_card_stride > 0) {
    s.mat_T_all_.assign(static_cast<size_t>(max_card_stride), 0.0f);
    s.mat_C_all_.assign(static_cast<size_t>(52) * max_card_stride, 0.0f);
    s.mat_U_total_.assign(static_cast<size_t>(max_card_stride), 0.0f);
    s.mat_U_card_.assign(static_cast<size_t>(52) * max_card_stride, 0.0f);
    s.mat_fold_base_.assign(static_cast<size_t>(max_card_stride), 0.0f);
    s.mat_ord_w_.assign(m, 0.0f);
    if (s.num_cont_ > 1) s.mat_cont_best_.assign(m, 0.0f);
  }

  const int R = static_cast<int>(s.river_cards_.size());
  const int sample_n = (cfg.river_samples <= 0 || cfg.river_samples >= R) ? R : cfg.river_samples;
  std::vector<int> river_idxs(sample_n);
  std::vector<float> root_v(m, 0.0f);

  const bool use_gadget = (gadget_player == 0 || gadget_player == 1) && opp_alt_values != nullptr &&
                          opp_alt_values->size() == kNumCombos;
  std::vector<float> compact_alt_v, gadget_regret, gadget_sigma, opp_enter_reach;
  if (use_gadget) {
    compact_alt_v.resize(m);
    for (size_t idx = 0; idx < m; ++idx) compact_alt_v[idx] = (*opp_alt_values)[active[idx]];
    gadget_regret.assign(2 * m, 0.0f);
    gadget_sigma.assign(2 * m, 0.5f);
    opp_enter_reach.assign(m, 0.0f);
  }

  for (int t = 1; t <= cfg.iterations; ++t) {
    if (sample_n == R) {
      std::iota(river_idxs.begin(), river_idxs.end(), 0);
    } else {
      for (int i = 0; i < sample_n; ++i)
        river_idxs[i] = ((t - 1) * sample_n + i) % R;
    }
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
          s.cfr(0, p, 0, t, opp_enter_reach.data(), river_idxs, root_v.data());
        } else {
          s.cfr(0, p, 0, t, s.compact_range_[1 - p].data(), river_idxs, root_v.data());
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
        s.cfr(0, p, 0, t, s.compact_range_[1 - p].data(), river_idxs, root_v.data());
    }
  }

  if (!keep_scratch) {
    for (auto* v : {&s.regret_, &s.sigma_buf_, &s.val_buf_, &s.reach_buf_, &s.bp_strat_,
                    &s.mat_T_all_, &s.mat_C_all_, &s.mat_U_total_, &s.mat_U_card_,
                    &s.mat_fold_base_, &s.mat_ord_w_, &s.mat_cont_best_})
      std::vector<float>().swap(*v);
    std::vector<double>().swap(s.pos_cum_);
    std::vector<int>().swap(s.last_disc_iter_);
    std::vector<LeafCache>().swap(s.leaves_);
    std::vector<RiverCardData>().swap(s.river_cards_);
    std::vector<uint32_t>().swap(s.local_bp_nodes_);
    std::vector<uint16_t>().swap(s.local_buckets_);
    std::vector<uint8_t>().swap(s.bp_node_loaded_);
    s.bp_ = nullptr;
  }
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
  max_depth_ = std::max(max_depth_, static_cast<int>(depth));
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
    nodes_[id].leaf_idx = num_leaves_++;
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
  max_actions_ = std::max(max_actions_, acts.size());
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

void TurnSolution::eval_showdown_on_river(int ri, double pay, const float* opp_reach,
                                          float* out) const {
  const RiverCardData& rd = river_cards_[ri];
  const int ord_n = static_cast<int>(rd.order.size());
  if (ord_n == 0) return;
  BlockersF total_all;
  for (int q = 0; q < ord_n; ++q) {
    const float w = opp_reach[rd.order[q]];
    if (w > 0.0f) total_all.add(rd.ord_c0[q], rd.ord_c1[q], w);
  }
  if (total_all.total <= 0.0f) return;
  const float fpay = static_cast<float>(pay);
  BlockersF U;
  U.total = -total_all.total;
  for (int c = 0; c < 52; ++c) U.card[c] = -total_all.card[c];
  const int ng = static_cast<int>(rd.rank_groups.size()) - 1;
  for (int g = 0; g < ng; ++g) {
    const int i = rd.rank_groups[g];
    const int j = rd.rank_groups[g + 1];
    for (int q = i; q < j; ++q) {
      const float w = opp_reach[rd.order[q]];
      if (w > 0.0f) U.add(rd.ord_c0[q], rd.ord_c1[q], w);
    }
    for (int q = i; q < j; ++q) {
      const uint8_t c0 = rd.ord_c0[q], c1 = rd.ord_c1[q];
      out[rd.order[q]] += fpay * (U.total - U.card[c0] - U.card[c1]);
    }
    for (int q = i; q < j; ++q) {
      const float w = opp_reach[rd.order[q]];
      if (w > 0.0f) U.add(rd.ord_c0[q], rd.ord_c1[q], w);
    }
  }
}

void TurnSolution::ensure_leaf_full(int n) const {
  const TreeNode& nd = nodes_[n];
  LeafCache& lc = leaves_[nd.leaf_idx];
  if (lc.full_built) return;
  const size_t K = local_buckets_.size();
  const size_t kk = K * K;
  lc.F0.assign(static_cast<size_t>(num_cont_) * kk, 0.0f);
  lc.S0.assign(static_cast<size_t>(num_cont_) * kk, 0.0f);
  lc.by_card.resize(river_cards_.size());

  std::vector<float> pi0(K, 1.0f), pi1(K, 1.0f);
  std::vector<uint16_t> nz0(K), nz1(K);
  std::iota(nz0.begin(), nz0.end(), uint16_t{0});
  std::iota(nz1.begin(), nz1.end(), uint16_t{0});
  const auto& sub = nd.river_sub;
  const auto& sub_bp = nd.river_sub_bp_idx;

  for (int c = 0; c < num_cont_; ++c) {
    float* F0_c = &lc.F0[static_cast<size_t>(c) * kk];
    float* S0_c = &lc.S0[static_cast<size_t>(c) * kk];
    auto walk = [&](auto& self, int sn, const std::vector<float>& p0,
                    const std::vector<uint16_t>& z0, const std::vector<float>& p1,
                    const std::vector<uint16_t>& z1) -> void {
      const BlueprintRiverNode& rn = sub[sn];
      if (rn.player < 0) {
        if (rn.folder >= 0) {
          const float pay0 = static_cast<float>(rn.folder == 0 ? -rn.contrib[0] : rn.contrib[1]);
          for (uint16_t b0 : z0) {
            const float w0 = pay0 * p0[b0];
            float* row = &F0_c[static_cast<size_t>(b0) * K];
            for (uint16_t b1 : z1) row[b1] += w0 * p1[b1];
          }
        } else {
          const float pay0 = static_cast<float>(rn.contrib[0]);
          for (uint16_t b0 : z0) {
            const float w0 = pay0 * p0[b0];
            float* row = &S0_c[static_cast<size_t>(b0) * K];
            for (uint16_t b1 : z1) row[b1] += w0 * p1[b1];
          }
        }
        return;
      }
      const int bp_idx = sub_bp[sn];
      ensure_bp_node(bp_idx);
      const size_t bp_base = static_cast<size_t>(bp_idx) * bp_bucket_stride_;
      const int na = static_cast<int>(rn.children.size());
      const auto& cur_p = (rn.player == 0) ? p0 : p1;
      const auto& cur_z = (rn.player == 0) ? z0 : z1;
      std::vector<float> next_p(K, 0.0f);
      std::vector<uint16_t> next_z;
      next_z.reserve(cur_z.size());
      std::vector<float> biased(na, 0.0f);
      for (int a = 0; a < na; ++a) {
        next_z.clear();
        for (uint16_t b : cur_z) {
          float pr = bp_strat_[(bp_base + b) * bp_action_stride_ + a];
          if (c > 0) {
            float sum = 0.0f;
            for (int aa = 0; aa < na; ++aa) {
              float w = bp_strat_[(bp_base + b) * bp_action_stride_ + aa];
              const Action::Kind kd = aa < static_cast<int>(rn.action_kinds.size())
                                          ? rn.action_kinds[aa]
                                          : Action::Check;
              const bool match = (c == 1 && kd == Action::Fold) ||
                                 (c == 2 && (kd == Action::Check || kd == Action::Call)) ||
                                 (c == 3 && kd == Action::Bet);
              if (match) w *= cont_bias_;
              biased[aa] = w;
              sum += w;
            }
            pr = sum > 0.0f ? biased[a] / sum : pr;
          }
          const float nw = cur_p[b] * pr;
          if (nw > 0.0f) {
            next_p[b] = nw;
            next_z.push_back(b);
          }
        }
        if (next_z.empty()) continue;
        if (rn.player == 0) {
          self(self, rn.children[a], next_p, next_z, p1, z1);
        } else {
          self(self, rn.children[a], p0, z0, next_p, next_z);
        }
        for (uint16_t b : next_z) next_p[b] = 0.0f;
      }
    };

    walk(walk, 0, pi0, nz0, pi1, nz1);
  }
  lc.full_built = true;
}

const TurnSolution::CardMat& TurnSolution::ensure_leaf_card(int n, int ri) const {
  const TreeNode& nd = nodes_[n];
  LeafCache& lc = leaves_[nd.leaf_idx];
  if (!lc.full_built) ensure_leaf_full(n);
  CardMat& cm = lc.by_card[ri];
  if (cm.built) return cm;

  const RiverCardData& rd = river_cards_[ri];
  const int kri = static_cast<int>(rd.card_local_buckets.size());
  const int st = (kri + 7) & ~7;
  const size_t K = local_buckets_.size();
  const size_t kk = K * K;
  const size_t cstride = static_cast<size_t>(kri) * st;
  cm.stride = st;
  cm.F0.assign(static_cast<size_t>(num_cont_) * cstride, 0.0f);
  cm.S0.assign(static_cast<size_t>(num_cont_) * cstride, 0.0f);
  cm.F1.assign(static_cast<size_t>(num_cont_) * cstride, 0.0f);
  cm.S1.assign(static_cast<size_t>(num_cont_) * cstride, 0.0f);
  for (int c = 0; c < num_cont_; ++c) {
    const float* F0_c = &lc.F0[static_cast<size_t>(c) * kk];
    const float* S0_c = &lc.S0[static_cast<size_t>(c) * kk];
    float* cmF0 = &cm.F0[static_cast<size_t>(c) * cstride];
    float* cmS0 = &cm.S0[static_cast<size_t>(c) * cstride];
    float* cmF1 = &cm.F1[static_cast<size_t>(c) * cstride];
    float* cmS1 = &cm.S1[static_cast<size_t>(c) * cstride];
    for (int i = 0; i < kri; ++i) {
      const uint16_t bi = rd.card_local_buckets[i];
      const float* f_src = &F0_c[static_cast<size_t>(bi) * K];
      const float* s_src = &S0_c[static_cast<size_t>(bi) * K];
      float* f0_dst = &cmF0[static_cast<size_t>(i) * st];
      float* s0_dst = &cmS0[static_cast<size_t>(i) * st];
      for (int j = 0; j < kri; ++j) {
        const uint16_t bj = rd.card_local_buckets[j];
        const float f = f_src[bj];
        const float s = s_src[bj];
        f0_dst[j] = f;
        s0_dst[j] = s;
        cmF1[static_cast<size_t>(j) * st + i] = -f;
        cmS1[static_cast<size_t>(j) * st + i] = s;
      }
    }
  }
  cm.built = true;
  return cm;
}

void TurnSolution::eval_river_leaf_matrix(int n, int p, int ri, float scale,
                                          const float* opp_reach, float* v_accum) const {
  const RiverCardData& rd = river_cards_[ri];
  const int ord_n = static_cast<int>(rd.order.size());
  if (ord_n == 0) return;

  float* ord_w = mat_ord_w_.data();
  float total_w = 0.0f;
  for (int q = 0; q < ord_n; ++q) {
    const float w = opp_reach[rd.order[q]];
    ord_w[q] = w;
    total_w += w;
  }
  if (total_w <= 0.0f) return;

  const CardMat& cm = ensure_leaf_card(n, ri);
  const int kri = static_cast<int>(rd.card_local_buckets.size());
  const int st = cm.stride;
  const size_t cstride = static_cast<size_t>(kri) * st;

  float* T_all = mat_T_all_.data();
  float* C_all = mat_C_all_.data();
  std::memset(T_all, 0, static_cast<size_t>(st) * sizeof(float));
  std::memset(C_all, 0, static_cast<size_t>(52 * st) * sizeof(float));

  for (int q = 0; q < ord_n; ++q) {
    const float w = ord_w[q];
    if (w <= 0.0f) continue;
    const int b = rd.ord_cbucket[q];
    T_all[b] += w;
    C_all[static_cast<size_t>(rd.ord_c0[q]) * st + b] += w;
    C_all[static_cast<size_t>(rd.ord_c1[q]) * st + b] += w;
  }

  float* fold_base = mat_fold_base_.data();
  float* U_total = mat_U_total_.data();
  float* U_card = mat_U_card_.data();
  const int num_groups = static_cast<int>(rd.rank_groups.size()) - 1;
  float* best = (num_cont_ > 1) ? mat_cont_best_.data() : nullptr;

  for (int c = 0; c < num_cont_; ++c) {
    const float* Fp = (p == 0 ? cm.F0.data() : cm.F1.data()) + static_cast<size_t>(c) * cstride;
    const float* Sp = (p == 0 ? cm.S0.data() : cm.S1.data()) + static_cast<size_t>(c) * cstride;
    for (int bh = 0; bh < kri; ++bh) {
      const float* frow = Fp + static_cast<size_t>(bh) * st;
      float acc = 0.0f;
      for (int b = 0; b < st; ++b) acc += frow[b] * T_all[b];
      fold_base[bh] = acc;
    }

    for (int b = 0; b < st; ++b) U_total[b] = -T_all[b];
    for (int i = 0; i < 52 * st; ++i) U_card[i] = -C_all[i];

    for (int g = 0; g < num_groups; ++g) {
      const int i = rd.rank_groups[g];
      const int j = rd.rank_groups[g + 1];
      for (int q = i; q < j; ++q) {
        const float w = ord_w[q];
        if (w <= 0.0f) continue;
        const int b = rd.ord_cbucket[q];
        U_total[b] += w;
        U_card[static_cast<size_t>(rd.ord_c0[q]) * st + b] += w;
        U_card[static_cast<size_t>(rd.ord_c1[q]) * st + b] += w;
      }
      for (int q = i; q < j; ++q) {
        const int bh = rd.ord_cbucket[q];
        const size_t c0_off = static_cast<size_t>(rd.ord_c0[q]) * st;
        const size_t c1_off = static_cast<size_t>(rd.ord_c1[q]) * st;
        const float* frow = Fp + static_cast<size_t>(bh) * st;
        const float* srow = Sp + static_cast<size_t>(bh) * st;
        const float* cc0 = C_all + c0_off;
        const float* cc1 = C_all + c1_off;
        const float* uc0 = U_card + c0_off;
        const float* uc1 = U_card + c1_off;
        float fold_sub = 0.0f;
        float sd_acc = 0.0f;
        for (int b = 0; b < st; ++b) {
          fold_sub += frow[b] * (cc0[b] + cc1[b]);
          sd_acc += srow[b] * (U_total[b] - uc0[b] - uc1[b]);
        }
        const float val = (fold_base[bh] - fold_sub + frow[bh] * ord_w[q]) + sd_acc;
        const int idx = rd.order[q];
        if (num_cont_ == 1) {
          v_accum[idx] += val * scale;
        } else if (c == 0 || val < best[idx]) {
          best[idx] = val;
        }
      }
      for (int q = i; q < j; ++q) {
        const float w = ord_w[q];
        if (w <= 0.0f) continue;
        const int b = rd.ord_cbucket[q];
        U_total[b] += w;
        U_card[static_cast<size_t>(rd.ord_c0[q]) * st + b] += w;
        U_card[static_cast<size_t>(rd.ord_c1[q]) * st + b] += w;
      }
    }
  }
  if (num_cont_ > 1) {
    for (int q = 0; q < ord_n; ++q) {
      const int idx = rd.order[q];
      v_accum[idx] += best[idx] * scale;
    }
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
    BlockersF b;
    for (int k = 0; k < m; ++k) {
      const float w = opp_reach[k];
      if (w > 0.0f) b.add(active_c0_[k], active_c1_[k], w);
    }
    const float pay = static_cast<float>(node.folder == p ? -node.contrib[p] : node.contrib[1 - p]);
    for (int k = 0; k < m; ++k)
      v[k] = pay * b.compatible(active_c0_[k], active_c1_[k], opp_reach[k]);
    return;
  }

  // Either turn all-in showdown or river leaf: average over sampled river cards.
  // For any compatible (h_p, h_opp) pair, 44 of the 48 remaining cards are valid river cards.
  const double scale =
      static_cast<double>(river_cards_.size()) / (static_cast<double>(river_idxs.size()) * 44.0);
  if (node.is_river_leaf) {
    const float fscale = static_cast<float>(scale);
    for (int ri : river_idxs) eval_river_leaf_matrix(n, p, ri, fscale, opp_reach, v);
  } else {
    const double pay = node.contrib[p] * scale;
    for (int ri : river_idxs) eval_showdown_on_river(ri, pay, opp_reach, v);
  }
}

void TurnSolution::cfr(int n, int p, int depth, int iter, const float* opp_reach,
                       const std::vector<int>& river_idxs, float* v_out) {
  const auto& node = nodes_[n];
  if (node.player < 0)
    return terminal_or_leaf(n, p, opp_reach, river_idxs, v_out);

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
    for (size_t a = 0; a < na; ++a)
      cfr(node.children[a], p, depth + 1, iter, opp_reach, river_idxs, val_base + a * m);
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
  const float strat_w =
      static_cast<float>(std::pow(static_cast<double>(iter) / (iter + 1), 2));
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
      sb[h] += strat_w * r;
      any |= (r > 0.0f);
    }
    if (!any) continue;
    cfr(node.children[a], p, depth + 1, iter, cr, river_idxs, cv);
    for (int h = 0; h < m; ++h) v_out[h] += cv[h];
  }
}

std::vector<float> TurnSolution::blueprint_cfv(const HandState& root, const Card board[4],
                                               const Range& ranges, const BlueprintPolicy& bp,
                                               int target_player,
                                               const TurnBoardCache* board_cache) {
  std::vector<float> out(kNumCombos, 0.0f);
  TurnSolverConfig cfg;
  cfg.iterations = 0;
  cfg.multi_continuation = false;
  cfg.safe_resolving = false;
  TurnSolution s = solve_impl(root, board, ranges, {}, bp, cfg, board_cache, true);
  const size_t m = s.num_active_;
  if (m == 0 || s.river_cards_.empty()) return out;

  const int R = static_cast<int>(s.river_cards_.size());
  const int step = std::max(1, R / 12);
  std::vector<int> river_idxs;
  for (int ri = 0; ri < R; ri += step) river_idxs.push_back(ri);

  auto eval_bp = [&](auto& self, int n, const HandState& st, const float* opp_reach,
                     float* v_out) -> void {
    const auto& node = s.nodes_[n];
    if (node.player < 0) return s.terminal_or_leaf(n, target_player, opp_reach, river_idxs, v_out);

    const size_t na = node.actions.size();
    std::vector<std::vector<float>> probs(na, std::vector<float>(m, 0.0f));
    for (size_t a = 0; a < na; ++a) {
      const std::vector<float> rp = bp.translated_range_probs(st, board, node.actions[a]);
      for (size_t h = 0; h < m; ++h) probs[a][h] = rp[s.active_combos_[h]];
    }
    int passive_idx = 0;
    for (size_t a = 0; a < na; ++a)
      if (node.actions[a].kind == Action::Check || node.actions[a].kind == Action::Call)
        passive_idx = static_cast<int>(a);
    for (size_t h = 0; h < m; ++h) {
      float sum = 0.0f;
      for (size_t a = 0; a < na; ++a) sum += probs[a][h];
      if (sum > 0.0f) {
        for (size_t a = 0; a < na; ++a) probs[a][h] /= sum;
      } else {
        probs[passive_idx][h] = 1.0f;
      }
    }

    std::fill(v_out, v_out + m, 0.0f);
    std::vector<float> child_v(m, 0.0f);
    if (node.player == target_player) {
      for (size_t a = 0; a < na; ++a) {
        HandState next = st;
        next.apply(node.actions[a]);
        self(self, node.children[a], next, opp_reach, child_v.data());
        for (size_t h = 0; h < m; ++h) v_out[h] += probs[a][h] * child_v[h];
      }
    } else {
      std::vector<float> next_reach(m, 0.0f);
      for (size_t a = 0; a < na; ++a) {
        bool any = false;
        for (size_t h = 0; h < m; ++h) {
          next_reach[h] = opp_reach[h] * probs[a][h];
          any |= (next_reach[h] > 0.0f);
        }
        if (!any) continue;
        HandState next = st;
        next.apply(node.actions[a]);
        self(self, node.children[a], next, next_reach.data(), child_v.data());
        for (size_t h = 0; h < m; ++h) v_out[h] += child_v[h];
      }
    }
  };

  std::vector<float> root_v(m, 0.0f);
  eval_bp(eval_bp, 0, root, s.compact_range_[1 - target_player].data(), root_v.data());
  for (size_t h = 0; h < m; ++h) out[s.active_combos_[h]] = root_v[h];
  return out;
}

}  // namespace pk
