#include "cfr/search_policy.h"

#include <chrono>
#include <stdexcept>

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

TurnSolverConfig default_turn_cfg(const RiverSolverConfig& cfg) {
  TurnSolverConfig tc;
  tc.first_bet = {0.5, 1.0};
  tc.raise = {1.0};
  tc.max_raises = cfg.max_raises;
  tc.iterations = cfg.iterations > 0 ? std::min(cfg.iterations, 50) : 0;
  tc.river_samples = 4;
  return tc;
}

int combo_of(const Card hole[2]) {
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if ((c.c[0] == hole[0] && c.c[1] == hole[1]) || (c.c[0] == hole[1] && c.c[1] == hole[0]))
      return k;
  }
  return -1;
}

}  // namespace

SearchPolicy::SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg)
    : bp_(blueprint), cfg_(std::move(cfg)), turn_cfg_(default_turn_cfg(cfg_)) {}

SearchPolicy::SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg,
                           TurnSolverConfig turn_cfg)
    : bp_(blueprint), cfg_(std::move(cfg)), turn_cfg_(std::move(turn_cfg)) {}

Range SearchPolicy::street_ranges(const HandState& real, const Card* board, int target_street) const {
  const int nb = target_street == 2 ? 4 : 5;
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
  for (auto& v : r) v.assign(kNumCombos, 1.0f);
  HandState st(real.config());
  for (const Action& a : actions_of(hist)) {
    if (st.street() >= target_street) break;
    const int s = static_cast<int>(st.to_act());
    const bool use_turn_search = (st.street() == 2 && turn_cfg_.iterations > 0);
    const std::vector<float> p =
        use_turn_search ? range_probs(st, board, a) : bp_.translated_range_probs(st, board, a);
    std::vector<float> next(kNumCombos);
    double total = 0;
    for (int k = 0; k < kNumCombos; ++k) total += next[k] = r[s][k] * p[k];
    if (total > 0) r[s] = std::move(next);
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
  const std::string hist_key = bkey + hist;
  const std::vector<Action> all = actions_of(hist);
  HandState root(real.config());
  size_t i = 0;
  while (i < all.size() && root.street() < 3) root.apply(all[i++]);
  const std::vector<Action> path(all.begin() + static_cast<long>(i), all.end());
  const std::string root_key = bkey + root.action_string();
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
    sol = std::make_shared<const RiverSolution>(
        RiverSolution::solve(root, board, river_ranges(real, board), path, cfg_));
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
  const std::string hist_key = bkey + hist;
  const std::vector<Action> all = actions_of(hist);
  HandState root(real.config());
  size_t i = 0;
  while (i < all.size() && root.street() < 2) root.apply(all[i++]);
  const std::vector<Action> path(all.begin() + static_cast<long>(i), all.end());
  const std::string root_key = bkey + root.action_string();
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
    sol = std::make_shared<const TurnSolution>(
        TurnSolution::solve(root, board, turn_ranges(real, board), path, bp_, turn_cfg_));
    std::lock_guard<std::mutex> lock(mu_);
    if (turn_cache_.size() > kMaxCache) turn_cache_.clear();
    turn_cache_[sol->has_off_tree() ? hist_key : root_key] = sol;
  }
  const int node = sol->find(path);
  if (node < 0) throw std::logic_error("turn path missing from solved tree");
  return {sol, node};
}

std::vector<std::pair<Action, float>> SearchPolicy::action_probs(const HandState& real, const Card hole[2],
                                                                 const Card* board) const {
  if (real.is_terminal() || real.street() < 2) return bp_.action_probs(real, hole, board);
  const int combo = combo_of(hole);
  std::vector<std::pair<Action, float>> out;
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
  if (real.is_terminal() || real.street() < 2) return bp_.range_probs(real, board, a);
  if (real.street() == 2 && turn_cfg_.iterations <= 0) return bp_.range_probs(real, board, a);
  const std::string want = a.str();
  std::vector<float> out(kNumCombos, 0.0f);
  CardMask used = 0;
  const int nb = real.street() == 2 ? 4 : 5;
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
  if (real.street() == 2) {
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
        st.street() == 3 || (st.street() == 2 && turn_cfg_.iterations > 0);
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
