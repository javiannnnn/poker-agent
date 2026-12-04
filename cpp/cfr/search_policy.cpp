#include "cfr/search_policy.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

#include "engine/eval.h"

namespace pk {
namespace {

constexpr size_t kMaxCache = 32;  // a hand needs only its own few states; ~2 MB each

std::vector<Action> actions_of(const std::string& s) {
  std::vector<Action> out;
  for (size_t i = 0; i < s.size();) {
    if (s[i] == '/') {
      ++i;
      continue;
    }
    size_t j = i + 1;
    if (s[i] == 'b')
      while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
    out.push_back(*Action::parse(s.substr(i, j - i)));
    i = j;
  }
  return out;
}

std::string board_key(const Card* board, int nb) {
  std::string k;
  for (int i = 0; i < nb; ++i) k += std::to_string(board[i]) + ",";
  return k;
}

int combo_of(const Card hole[2]) {
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if ((c.c[0] == hole[0] && c.c[1] == hole[1]) || (c.c[0] == hole[1] && c.c[1] == hole[0]))
      return k;
  }
  return -1;
}

std::vector<float> blueprint_river_cfv(const HandState& root, const Card board[5],
                                       const Range& ranges, const BlueprintPolicy& bp,
                                       int target_player) {
  std::vector<float> out(kNumCombos, 0.0f);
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
  const size_t m = active.size();
  if (m == 0) return out;
  std::sort(active.begin(), active.end());

  std::vector<uint8_t> c0(m), c1(m);
  std::vector<uint16_t> bucket(m);
  std::vector<float> opp_init(m);
  for (size_t idx = 0; idx < m; ++idx) {
    const Combo& c = combos()[active[idx].second];
    c0[idx] = c.c[0];
    c1[idx] = c.c[1];
    bucket[idx] = bp.river_bucket_unchecked(c.c, board);
    opp_init[idx] = ranges[1 - target_player][active[idx].second];
  }
  std::vector<int> rank_groups;
  for (size_t i = 0; i < m;) {
    rank_groups.push_back(static_cast<int>(i));
    const uint32_t rk = active[i].first;
    while (i < m && active[i].first == rk) ++i;
  }
  rank_groups.push_back(static_cast<int>(m));

  const std::vector<BlueprintRiverNode> sub = bp.river_subtree(root);
  auto walk = [&](auto& self, int sn, const float* opp_reach, float* v_out) -> void {
    const BlueprintRiverNode& rn = sub[sn];
    if (rn.player < 0) {
      double total = 0.0, card_sum[52] = {};
      for (size_t i = 0; i < m; ++i) {
        const float w = opp_reach[i];
        if (w > 0.0f) {
          total += w;
          card_sum[c0[i]] += w;
          card_sum[c1[i]] += w;
        }
      }
      if (total <= 0.0) {
        std::fill(v_out, v_out + m, 0.0f);
        return;
      }
      if (rn.folder >= 0) {
        const float pay = static_cast<float>(rn.folder == target_player ? -rn.contrib[target_player]
                                                                        : rn.contrib[1 - target_player]);
        for (size_t i = 0; i < m; ++i)
          v_out[i] = pay * static_cast<float>(total - card_sum[c0[i]] - card_sum[c1[i]] + opp_reach[i]);
        return;
      }
      const float pay = static_cast<float>(rn.contrib[target_player]);
      double u_total = -total, u_card[52];
      for (int c = 0; c < 52; ++c) u_card[c] = -card_sum[c];
      const int ng = static_cast<int>(rank_groups.size()) - 1;
      for (int g = 0; g < ng; ++g) {
        const int i = rank_groups[g], j = rank_groups[g + 1];
        for (int q = i; q < j; ++q) {
          const float w = opp_reach[q];
          if (w > 0.0f) {
            u_total += w;
            u_card[c0[q]] += w;
            u_card[c1[q]] += w;
          }
        }
        for (int q = i; q < j; ++q)
          v_out[q] = pay * static_cast<float>(u_total - u_card[c0[q]] - u_card[c1[q]]);
        for (int q = i; q < j; ++q) {
          const float w = opp_reach[q];
          if (w > 0.0f) {
            u_total += w;
            u_card[c0[q]] += w;
            u_card[c1[q]] += w;
          }
        }
      }
      return;
    }

    const size_t na = rn.children.size();
    std::vector<float> strat(m * na, 0.0f);
    std::vector<float> tmp(na, 0.0f);
    for (size_t i = 0; i < m; ++i) {
      bp.average_strategy_into(rn.bp_node, bucket[i], tmp.data());
      for (size_t a = 0; a < na; ++a) strat[a * m + i] = tmp[a];
    }
    std::fill(v_out, v_out + m, 0.0f);
    std::vector<float> cv(m, 0.0f);
    if (rn.player == target_player) {
      for (size_t a = 0; a < na; ++a) {
        self(self, rn.children[a], opp_reach, cv.data());
        for (size_t i = 0; i < m; ++i) v_out[i] += strat[a * m + i] * cv[i];
      }
    } else {
      std::vector<float> next_reach(m, 0.0f);
      for (size_t a = 0; a < na; ++a) {
        bool any = false;
        for (size_t i = 0; i < m; ++i) {
          next_reach[i] = opp_reach[i] * strat[a * m + i];
          any |= (next_reach[i] > 0.0f);
        }
        if (!any) continue;
        self(self, rn.children[a], next_reach.data(), cv.data());
        for (size_t i = 0; i < m; ++i) v_out[i] += cv[i];
      }
    }
  };

  std::vector<float> root_v(m, 0.0f);
  walk(walk, 0, opp_init.data(), root_v.data());
  for (size_t idx = 0; idx < m; ++idx) out[active[idx].second] = root_v[idx];
  return out;
}

}  // namespace

TurnSolverConfig default_turn_cfg(const RiverSolverConfig& cfg) {
  TurnSolverConfig tc;
  tc.first_bet = {0.5, 1.0};
  tc.raise = {1.0};
  tc.max_raises = cfg.max_raises;
  tc.iterations = cfg.iterations > 0 ? std::min(cfg.iterations, 150) : 0;
  tc.river_samples = 8;
  tc.multi_continuation = true;
  tc.safe_resolving = cfg.safe_resolving;
  return tc;
}

FlopSolverConfig default_flop_cfg(const RiverSolverConfig& cfg) {
  FlopSolverConfig fc;
  fc.first_bet = {0.33, 0.75};
  fc.raise = {1.0};
  fc.max_raises = cfg.max_raises;
  fc.iterations = cfg.iterations > 0 ? std::min(cfg.iterations, 60) : 0;
  fc.turn_samples = 8;
  fc.safe_resolving = cfg.safe_resolving;
  return fc;
}

SearchPolicy::SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg)
    : bp_(blueprint),
      cfg_(std::move(cfg)),
      turn_cfg_(default_turn_cfg(cfg_)),
      flop_cfg_(default_flop_cfg(cfg_)) {}

SearchPolicy::SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg,
                           TurnSolverConfig turn_cfg)
    : bp_(blueprint),
      cfg_(std::move(cfg)),
      turn_cfg_(std::move(turn_cfg)),
      flop_cfg_(default_flop_cfg(cfg_)) {}

SearchPolicy::SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg,
                           TurnSolverConfig turn_cfg, FlopSolverConfig flop_cfg)
    : bp_(blueprint),
      cfg_(std::move(cfg)),
      turn_cfg_(std::move(turn_cfg)),
      flop_cfg_(std::move(flop_cfg)) {}

Range SearchPolicy::street_ranges(const HandState& real, const Card* board, int target_street) const {
  const int nb = target_street == 1 ? 3 : (target_street == 2 ? 4 : 5);
  const std::string hist = real.action_string();
  std::string pre = hist;
  int slashes = 0;
  size_t cut = hist.size();
  for (size_t i = 0; i < hist.size(); ++i) {
    if (hist[i] == '/' && ++slashes == target_street) {
      cut = i + 1;
      break;
    }
  }
  pre = hist.substr(0, cut);
  const std::string key = std::to_string(target_street) + ":" + board_key(board, nb) + pre;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto it = range_cache_.find(key); it != range_cache_.end()) return it->second;
  }
  Range r;
  int start_street = 0;
  if (target_street == 3) {
    r = street_ranges(real, board, 2);
    start_street = 2;
  } else if (target_street == 2) {
    r = street_ranges(real, board, 1);
    start_street = 1;
  } else {
    for (auto& v : r) v.assign(kNumCombos, 1.0f);
  }
  HandState st(real.config());
  for (const Action& a : actions_of(hist)) {
    if (st.street() >= target_street) break;
    if (st.street() >= start_street) {
      const int s = static_cast<int>(st.to_act());
      const bool use_search = (st.street() == 2 && turn_cfg_.iterations > 0) ||
                              (st.street() == 1 && flop_cfg_.iterations > 0);
      const std::vector<float> p =
          use_search ? range_probs(st, board, a) : bp_.translated_range_probs(st, board, a);
      std::vector<float> next(kNumCombos);
      double total = 0;
      for (int k = 0; k < kNumCombos; ++k) total += next[k] = r[s][k] * p[k];
      if (total > 0) r[s] = std::move(next);
    }
    st.apply(a);
  }
  CardMask used = 0;
  for (int i = 0; i < nb; ++i) used |= card_bit(board[i]);
  for (auto& v : r) {
    double total = 0;
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) v[k] = 0;
      total += v[k];
    }
    if (total > 0)
      for (float& x : v) x = static_cast<float>(x / total);
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (range_cache_.size() > kMaxCache) range_cache_.clear();
  range_cache_[key] = r;
  return r;
}

Range SearchPolicy::turn_ranges(const HandState& real, const Card board[4]) const {
  return street_ranges(real, board, 2);
}

Range SearchPolicy::river_ranges(const HandState& real, const Card board[5]) const {
  return street_ranges(real, board, 3);
}

SearchPolicy::Solved SearchPolicy::solved(const HandState& real, const Card board[5]) const {
  const std::string hist = real.action_string();
  const std::string bkey = board_key(board, 5);
  const int gadget_player = cfg_.safe_resolving ? (1 - static_cast<int>(real.to_act())) : -1;
  const std::string gkey = gadget_player >= 0 ? "|g=" + std::to_string(gadget_player) : "";
  const std::string hist_key = bkey + hist + gkey;
  const std::vector<Action> all = actions_of(hist);
  HandState root(real.config());
  size_t i = 0;
  while (i < all.size() && root.street() < 3) root.apply(all[i++]);
  const std::vector<Action> path(all.begin() + static_cast<long>(i), all.end());
  const std::string root_key = bkey + root.action_string() + gkey;
  std::shared_ptr<const RiverSolution> sol;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto it = cache_.find(hist_key); it != cache_.end()) {
      sol = it->second;
    } else if (auto rit = cache_.find(root_key); rit != cache_.end() && rit->second->find(path) >= 0) {
      sol = rit->second;
    }
  }
  if (!sol) {
    const Range rr = river_ranges(real, board);
    if (gadget_player >= 0) {
      const std::vector<float> alt_v = blueprint_river_cfv(root, board, rr, bp_, gadget_player);
      sol = std::make_shared<const RiverSolution>(
          RiverSolution::solve(root, board, rr, path, cfg_, &alt_v, gadget_player));
    } else {
      sol = std::make_shared<const RiverSolution>(RiverSolution::solve(root, board, rr, path, cfg_));
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (cache_.size() > kMaxCache) cache_.clear();
    cache_[sol->has_off_tree() ? hist_key : root_key] = sol;
  }
  const int node = sol->find(path);
  if (node < 0) throw std::logic_error("river path missing from solved tree");
  return {sol, node};
}

SearchPolicy::SolvedTurn SearchPolicy::solved_turn(const HandState& real, const Card board[4]) const {
  const std::string hist = real.action_string();
  const std::string bkey = board_key(board, 4);
  const int gadget_player = turn_cfg_.safe_resolving ? (1 - static_cast<int>(real.to_act())) : -1;
  const std::string gkey = gadget_player >= 0 ? "|g=" + std::to_string(gadget_player) : "";
  const std::string hist_key = bkey + hist + gkey;
  const std::vector<Action> all = actions_of(hist);
  HandState root(real.config());
  size_t i = 0;
  while (i < all.size() && root.street() < 2) root.apply(all[i++]);
  const std::vector<Action> path(all.begin() + static_cast<long>(i), all.end());
  const std::string root_key = bkey + root.action_string() + gkey;
  std::shared_ptr<const TurnSolution> sol;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto it = turn_cache_.find(hist_key); it != turn_cache_.end()) {
      sol = it->second;
    } else if (auto rit = turn_cache_.find(root_key);
               rit != turn_cache_.end() && rit->second->find(path) >= 0) {
      sol = rit->second;
    }
  }
  if (!sol) {
    const Range tr = turn_ranges(real, board);
    if (gadget_player >= 0) {
      const std::vector<float> alt_v = TurnSolution::blueprint_cfv(
          root, board, tr, bp_, gadget_player, turn_board_cache_.get());
      sol = std::make_shared<const TurnSolution>(TurnSolution::solve(
          root, board, tr, path, bp_, turn_cfg_, turn_board_cache_.get(), &alt_v, gadget_player));
    } else {
      sol = std::make_shared<const TurnSolution>(TurnSolution::solve(
          root, board, tr, path, bp_, turn_cfg_, turn_board_cache_.get()));
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (turn_cache_.size() > kMaxCache) turn_cache_.clear();
    turn_cache_[sol->has_off_tree() ? hist_key : root_key] = sol;
  }
  const int node = sol->find(path);
  if (node < 0) throw std::logic_error("turn path missing from solved tree");
  return {sol, node};
}

SearchPolicy::SolvedFlop SearchPolicy::solved_flop(const HandState& real, const Card board[3]) const {
  const std::string hist = real.action_string();
  const std::string bkey = board_key(board, 3);
  const int gadget_player = flop_cfg_.safe_resolving ? (1 - static_cast<int>(real.to_act())) : -1;
  const std::string gkey = gadget_player >= 0 ? "|g=" + std::to_string(gadget_player) : "";
  const std::string hist_key = bkey + hist + gkey;
  const std::vector<Action> all = actions_of(hist);
  HandState root(real.config());
  size_t i = 0;
  while (i < all.size() && root.street() < 1) root.apply(all[i++]);
  const std::vector<Action> path(all.begin() + static_cast<long>(i), all.end());
  const std::string root_key = bkey + root.action_string() + gkey;
  std::shared_ptr<const FlopSolution> sol;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto it = flop_cache_.find(hist_key); it != flop_cache_.end()) {
      sol = it->second;
    } else if (auto rit = flop_cache_.find(root_key);
               rit != flop_cache_.end() && rit->second->find(path) >= 0) {
      sol = rit->second;
    }
  }
  if (!sol) {
    const Range fr = street_ranges(real, board, 1);
    if (gadget_player >= 0) {
      const std::vector<float> alt_v =
          FlopSolution::blueprint_cfv(root, board, fr, bp_, gadget_player);
      sol = std::make_shared<const FlopSolution>(
          FlopSolution::solve(root, board, fr, path, bp_, flop_cfg_, &alt_v, gadget_player));
    } else {
      sol = std::make_shared<const FlopSolution>(
          FlopSolution::solve(root, board, fr, path, bp_, flop_cfg_));
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (flop_cache_.size() > kMaxCache) flop_cache_.clear();
    flop_cache_[sol->has_off_tree() ? hist_key : root_key] = sol;
  }
  const int node = sol->find(path);
  if (node < 0) throw std::logic_error("flop path missing from solved tree");
  return {sol, node};
}

std::vector<std::pair<Action, float>> SearchPolicy::action_probs(const HandState& real, const Card hole[2],
                                                                 const Card* board) const {
  if (real.is_terminal() || real.street() < 1) return bp_.action_probs(real, hole, board);
  const int combo = combo_of(hole);
  std::vector<std::pair<Action, float>> out;
  if (real.street() == 1) {
    if (flop_cfg_.iterations <= 0) return bp_.action_probs(real, hole, board);
    const auto [sol, n] = solved_flop(real, board);
    for (size_t a = 0; a < sol->actions(n).size(); ++a)
      out.emplace_back(sol->actions(n)[a], sol->prob(n, static_cast<int>(a), combo));
    return out;
  }
  if (real.street() == 2) {
    if (turn_cfg_.iterations <= 0) return bp_.action_probs(real, hole, board);
    const auto [sol, n] = solved_turn(real, board);
    for (size_t a = 0; a < sol->actions(n).size(); ++a)
      out.emplace_back(sol->actions(n)[a], sol->prob(n, static_cast<int>(a), combo));
    return out;
  }
  const auto [sol, n] = solved(real, board);
  for (size_t a = 0; a < sol->actions(n).size(); ++a)
    out.emplace_back(sol->actions(n)[a], sol->prob(n, static_cast<int>(a), combo));
  return out;
}

std::vector<float> SearchPolicy::range_probs(const HandState& real, const Card* board, const Action& a) const {
  if (real.is_terminal() || real.street() < 1) return bp_.range_probs(real, board, a);
  if (real.street() == 1 && flop_cfg_.iterations <= 0) return bp_.range_probs(real, board, a);
  if (real.street() == 2 && turn_cfg_.iterations <= 0) return bp_.range_probs(real, board, a);
  const std::string want = a.str();
  std::vector<float> out(kNumCombos, 0.0f);
  CardMask used = 0;
  const int nb = real.street() == 1 ? 3 : (real.street() == 2 ? 4 : 5);
  for (int i = 0; i < nb; ++i) used |= card_bit(board[i]);

  auto fill = [&](const auto& sol, int n) {
    int ai = -1;
    for (size_t i = 0; i < sol->actions(n).size(); ++i)
      if (sol->actions(n)[i].str() == want) ai = static_cast<int>(i);
    if (ai < 0) return;
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (!(used & (card_bit(c.c[0]) | card_bit(c.c[1])))) out[k] = sol->prob(n, ai, k);
    }
  };
  if (real.street() == 1) {
    const auto [sol, n] = solved_flop(real, board);
    fill(sol, n);
  } else if (real.street() == 2) {
    const auto [sol, n] = solved_turn(real, board);
    fill(sol, n);
  } else {
    const auto [sol, n] = solved(real, board);
    fill(sol, n);
  }
  return out;
}

Action SearchPolicy::act(const HandState& real, const Card hole[2], const Card* board,
                         std::mt19937_64& rng) const {
  const auto probs = action_probs(real, hole, board);
  double r = std::uniform_real_distribution<double>(0, 1)(rng);
  for (const auto& [a, p] : probs)
    if ((r -= p) < 0) return a;
  return probs.back().first;
}

Range SearchPolicy::bayesian_ranges(const HandState& real, const Card* board) const {
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 1.0f);
  HandState st(real.config());
  for (const Action& a : actions_of(real.action_string())) {
    const int s = static_cast<int>(st.to_act());
    const bool use_search =
        st.street() == 3 || (st.street() == 2 && turn_cfg_.iterations > 0) ||
        (st.street() == 1 && flop_cfg_.iterations > 0);
    const std::vector<float> p =
        use_search ? range_probs(st, board, a) : bp_.translated_range_probs(st, board, a);
    std::vector<float> next(kNumCombos);
    double total = 0.0;
    for (int k = 0; k < kNumCombos; ++k) total += next[k] = r[s][k] * p[k];
    if (total > 0.0) r[s] = std::move(next);
    st.apply(a);
  }
  static constexpr int kBoardLen[4] = {0, 3, 4, 5};
  const int nb = kBoardLen[real.street()];
  CardMask used = 0;
  for (int i = 0; i < nb; ++i) used |= card_bit(board[i]);
  for (auto& v : r) {
    double total = 0.0;
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) v[k] = 0.0f;
      total += v[k];
    }
    if (total > 0.0)
      for (float& x : v) x = static_cast<float>(x / total);
  }
  return r;
}

SearchPolicy::RiverInspection SearchPolicy::inspect_river(const HandState& real, const Card hole[2],
                                                          const Card* board) const {
  if (real.street() != 3 || real.is_terminal())
    throw std::invalid_argument("inspect_river requires live river state");
  const auto t0 = std::chrono::steady_clock::now();
  const auto [sol, n] = solved(real, board);
  const auto t1 = std::chrono::steady_clock::now();

  int combo = -1;
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if ((c.c[0] == hole[0] && c.c[1] == hole[1]) || (c.c[0] == hole[1] && c.c[1] == hole[0]))
      combo = k;
  }

  RiverInspection out;
  out.iterations = cfg_.iterations;
  out.active_combos = sol->num_active();
  out.num_nodes = sol->num_nodes();
  out.solve_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  out.exploitability_chips = sol->exploitability();
  out.exploitability_pot_pct =
      real.pot() > 0 ? (out.exploitability_chips / static_cast<double>(real.pot())) * 100.0 : 0.0;
  out.actions = sol->action_stats(n, combo, real.config().bb);
  out.blueprint_probs = bp_.action_probs(real, hole, board);
  out.child_summaries = sol->child_summaries(n);
  return out;
}

}  // namespace pk
