#include "cfr/search_policy.h"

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

std::string board_key(const Card board[5]) {
  std::string k;
  for (int i = 0; i < 5; ++i) k += std::to_string(board[i]) + ",";
  return k;
}

}  // namespace

SearchPolicy::SearchPolicy(const BlueprintPolicy& blueprint, RiverSolverConfig cfg)
    : bp_(blueprint), cfg_(std::move(cfg)) {}

Range SearchPolicy::river_ranges(const HandState& real, const Card board[5]) const {
  // Key on the history up to the end of the turn.
  const std::string hist = real.action_string();
  const std::string pre = hist.substr(0, hist.rfind('/') + 1);
  const std::string key = board_key(board) + pre;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto it = range_cache_.find(key); it != range_cache_.end()) return it->second;
  }
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 1.0f);
  HandState st(real.config());
  for (const Action& a : actions_of(hist)) {
    if (st.street() == 3) break;
    const int s = static_cast<int>(st.to_act());
    const std::vector<float> p = bp_.translated_range_probs(st, board, a);
    std::vector<float> next(kNumCombos);
    double total = 0;
    for (int k = 0; k < kNumCombos; ++k) total += next[k] = r[s][k] * p[k];
    if (total > 0) r[s] = std::move(next);  // else keep the prior: the blueprint never plays this line
    st.apply(a);
  }
  CardMask used = 0;
  for (int i = 0; i < 5; ++i) used |= card_bit(board[i]);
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

SearchPolicy::Solved SearchPolicy::solved(const HandState& real, const Card board[5]) const {
  const std::string hist = real.action_string();
  const std::string key = board_key(board) + hist;
  const std::vector<Action> all = actions_of(hist);
  // Split the history at the start of the river.
  HandState root(real.config());
  size_t i = 0;
  while (i < all.size() && root.street() < 3) root.apply(all[i++]);
  const std::vector<Action> path(all.begin() + static_cast<long>(i), all.end());
  std::shared_ptr<const RiverSolution> sol;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto it = cache_.find(key); it != cache_.end()) sol = it->second;
  }
  if (!sol) {
    sol = std::make_shared<const RiverSolution>(
        RiverSolution::solve(root, board, river_ranges(real, board), path, cfg_));
    std::lock_guard<std::mutex> lock(mu_);
    if (cache_.size() > kMaxCache) cache_.clear();
    cache_[key] = sol;
  }
  const int node = sol->find(path);
  if (node < 0) throw std::logic_error("river path missing from solved tree");
  return {sol, node};
}

std::vector<std::pair<Action, float>> SearchPolicy::action_probs(const HandState& real, const Card hole[2],
                                                                 const Card* board) const {
  if (real.street() < 3 || real.is_terminal()) return bp_.action_probs(real, hole, board);
  const auto [sol, n] = solved(real, board);
  int combo = -1;
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if ((c.c[0] == hole[0] && c.c[1] == hole[1]) || (c.c[0] == hole[1] && c.c[1] == hole[0])) combo = k;
  }
  std::vector<std::pair<Action, float>> out;
  for (size_t a = 0; a < sol->actions(n).size(); ++a)
    out.emplace_back(sol->actions(n)[a], sol->prob(n, static_cast<int>(a), combo));
  return out;
}

std::vector<float> SearchPolicy::range_probs(const HandState& real, const Card* board, const Action& a) const {
  if (real.street() < 3 || real.is_terminal()) return bp_.range_probs(real, board, a);
  const auto [sol, n] = solved(real, board);
  const std::string want = a.str();
  int ai = -1;
  for (size_t i = 0; i < sol->actions(n).size(); ++i)
    if (sol->actions(n)[i].str() == want) ai = static_cast<int>(i);
  std::vector<float> out(kNumCombos, 0.0f);
  if (ai < 0) return out;
  CardMask used = 0;
  for (int i = 0; i < 5; ++i) used |= card_bit(board[i]);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (!(used & (card_bit(c.c[0]) | card_bit(c.c[1])))) out[k] = sol->prob(n, ai, k);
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

}  // namespace pk
