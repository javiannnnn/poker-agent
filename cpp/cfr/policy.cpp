#include "cfr/policy.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include "abstraction/card_abstraction.h"
#include "cfr/checkpoint.h"

namespace pk {
namespace fs = std::filesystem;
namespace {

std::string read_file(const fs::path& p) {
  std::ifstream f(p);
  if (!f) throw std::runtime_error("cannot read " + p.string());
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// Actions of a hand in order, from the engine's action string.
std::vector<Action> history(const HandState& st) {
  std::vector<Action> out;
  const std::string s = st.action_string();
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

// Pot fraction of a bet to `to` in state st (inverse of bet_to_for_fraction).
double fraction_of(const HandState& st, int to) {
  const LegalActions la = st.legal();
  const int street_max = st.street_committed(st.to_act()) + la.call_amount;
  return static_cast<double>(to - street_max) / (st.pot() + la.call_amount);
}

// Uniform [0, 1) value fixed by `key` (FNV-1a), so a translation is a function of history.
double stable_uniform(const std::string& key) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : key) h = (h ^ c) * 1099511628211ull;
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdull;
  h ^= h >> 33;
  return static_cast<double>(h >> 11) * 0x1.0p-53;
}

Action passive(const HandState& st) {
  return st.legal().check ? Action{Action::Check} : Action{Action::Call};
}

void purify_probs(float* probs, int n, float threshold) {
  if (threshold <= 0.0f || n <= 0) return;
  float max_p = 0.0f;
  for (int i = 0; i < n; ++i) max_p = std::max(max_p, probs[i]);
  if (max_p < threshold) return;
  float sum = 0.0f;
  for (int i = 0; i < n; ++i) {
    if (probs[i] < threshold) probs[i] = 0.0f;
    else sum += probs[i];
  }
  if (sum > 0.0f) {
    const float inv = 1.0f / sum;
    for (int i = 0; i < n; ++i) probs[i] *= inv;
  }
}

std::shared_ptr<const CardAbstraction> cached_abstraction(const fs::path& dir) {
  static std::mutex mu;
  static std::map<std::string, std::weak_ptr<const CardAbstraction>> cache;
  std::error_code ec;
  const fs::path canon = fs::weakly_canonical(dir, ec);
  const std::string key = ec ? dir.lexically_normal().string() : canon.string();
  std::lock_guard<std::mutex> lock(mu);
  if (auto sp = cache[key].lock()) return sp;
  auto sp = std::make_shared<const CardAbstraction>(CardAbstraction::load(dir));
  cache[key] = sp;
  return sp;
}

std::string betting_key(const BettingAbstraction& ba) {
  std::ostringstream ss;
  ss << ba.name << '|';
  for (int s = 0; s < 4; ++s) {
    ss << ba.max_raises[s] << ':';
    for (double f : ba.first_bet[s]) ss << f << ',';
    ss << ';';
    for (double f : ba.raise[s]) ss << f << ',';
    ss << '/';
  }
  return ss.str();
}

std::shared_ptr<const BettingTree> cached_tree(const BettingAbstraction& ba) {
  static std::mutex mu;
  static std::map<std::string, std::weak_ptr<const BettingTree>> cache;
  const std::string key = betting_key(ba);
  std::lock_guard<std::mutex> lock(mu);
  if (auto sp = cache[key].lock()) return sp;
  auto sp = std::make_shared<const BettingTree>(BettingTree::build(ba));
  cache[key] = sp;
  return sp;
}

}  // namespace

double translate_low_prob(double A, double B, double x) {
  if (x <= A) return 1.0;
  if (x >= B) return 0.0;
  return ((B - x) * (1 + A)) / ((B - A) * (1 + x));
}

struct BlueprintPolicy::Impl {
  std::shared_ptr<const CardAbstraction> ca;
  std::shared_ptr<const BettingTree> tree;
  StrategyTable table;

  Impl(std::shared_ptr<const CardAbstraction> a, std::shared_ptr<const BettingTree> t,
       StrategyTable tbl)
      : ca(std::move(a)), tree(std::move(t)), table(std::move(tbl)) {}

  // Index of the tree child at node n (tree state ts) that real action `a` (in real
  // state rs) maps to.
  int map_child(uint32_t n, const HandState& ts, const HandState& rs, const Action& a) const {
    const Node& node = tree->node(n);
    int passive_i = -1, fold_i = -1;
    std::vector<std::pair<double, int>> bets;  // (fraction in tree state, child index)
    int allin_i = -1;
    for (int i = 0; i < node.num_actions; ++i) {
      const Action& t = tree->action(n, i);
      if (t.kind == Action::Fold) fold_i = i;
      else if (t.kind == Action::Check || t.kind == Action::Call) passive_i = i;
      else {
        bets.emplace_back(fraction_of(ts, t.to), i);
        if (t.to == ts.legal().max_to) allin_i = i;
      }
    }
    if (a.kind == Action::Fold) return fold_i >= 0 ? fold_i : passive_i;
    if (a.kind != Action::Bet || bets.empty()) return passive_i;
    if (a.to == rs.legal().max_to && allin_i >= 0) return allin_i;
    const double x = fraction_of(rs, a.to);
    std::sort(bets.begin(), bets.end());
    if (x <= bets.front().first) return bets.front().second;
    if (x >= bets.back().first) return bets.back().second;
    for (size_t k = 0; k + 1 < bets.size(); ++k) {
      const auto [A, ia] = bets[k];
      const auto [B, ib] = bets[k + 1];
      if (x >= A && x <= B) {
        const double p = translate_low_prob(A, B, x);
        return stable_uniform(rs.action_string() + "|" + a.str()) < p ? ia : ib;
      }
    }
    return bets.back().second;
  }

  // Real-game action each tree child of node n (tree state ts) is played as in `real`.
  // Depends only on the betting state, not the cards.
  std::vector<Action> real_actions(uint32_t n, const HandState& ts, const HandState& real) const {
    const Node& node = tree->node(n);
    const LegalActions la = real.legal();
    std::vector<Action> out;
    for (int i = 0; i < node.num_actions; ++i) {
      const Action& t = tree->action(n, i);
      Action r = passive(real);
      if (t.kind == Action::Fold && la.fold) r = {Action::Fold};
      else if (t.kind == Action::Bet && la.bet)
        r = t.to == ts.legal().max_to ? Action{Action::Bet, la.max_to}
                                      : Action{Action::Bet, bet_to_for_fraction(real, fraction_of(ts, t.to))};
      if (!HandState(real).apply(r)) r = passive(real);
      out.push_back(r);
    }
    return out;
  }

  // Replays the real history; returns (node, tree state at node).
  std::pair<uint32_t, HandState> locate(const HandState& real) const {
    uint32_t n = tree->root();
    HandState ts, rs;
    for (const Action& a : history(real)) {
      if (tree->node(n).player == -1) break;
      const int i = map_child(n, ts, rs, a);
      ts.apply(tree->action(n, i));
      rs.apply(a);
      n = tree->child(n, i);
    }
    return {n, ts};
  }
};

BlueprintPolicy::BlueprintPolicy(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
BlueprintPolicy::BlueprintPolicy(BlueprintPolicy&&) noexcept = default;
BlueprintPolicy::~BlueprintPolicy() = default;

BlueprintPolicy BlueprintPolicy::load(const fs::path& blueprint_dir, const fs::path& abstraction_dir,
                                      const BettingAbstraction& betting) {
  auto ca = cached_abstraction(abstraction_dir);
  auto tree = cached_tree(betting);
  const std::array<int, 4> nb = {ca->num_buckets(0), ca->num_buckets(1), ca->num_buckets(2),
                                 ca->num_buckets(3)};
  StrategyTable tbl = load_strategy_table(blueprint_dir / "checkpoint.bin", *tree, nb,
                                          read_file(abstraction_dir / "meta.json"));
  auto impl = std::make_unique<Impl>(std::move(ca), std::move(tree), std::move(tbl));
  return BlueprintPolicy(std::move(impl));
}

uint32_t BlueprintPolicy::locate(const HandState& real) const { return impl_->locate(real).first; }

size_t BlueprintPolicy::strategy_bytes() const { return impl_->table.memory_bytes(); }

const Node& BlueprintPolicy::node(uint32_t n) const { return impl_->tree->node(n); }

std::vector<std::pair<Action, float>> BlueprintPolicy::action_probs(const HandState& real,
                                                                    const Card hole[2],
                                                                    const Card* board) const {
  if (real.is_terminal()) throw std::invalid_argument("hand is over");
  const auto [n, ts] = impl_->locate(real);
  const Node& node = impl_->tree->node(n);
  const std::vector<std::pair<Action, float>> fallback = {{passive(real), 1.0f}};
  if (node.player == -1 || node.street != real.street()) return fallback;

  const auto strat = impl_->table.average_strategy(n, impl_->ca->bucket(node.street, hole, board));
  const std::vector<Action> mapped = impl_->real_actions(n, ts, real);
  std::map<std::string, std::pair<Action, float>> merged;
  for (int i = 0; i < node.num_actions; ++i) {
    auto& slot = merged[mapped[i].str()];
    slot.first = mapped[i];
    slot.second += strat[i];
  }
  std::vector<std::pair<Action, float>> out;
  std::vector<float> probs;
  out.reserve(merged.size());
  probs.reserve(merged.size());
  float total = 0;
  for (auto& [_, v] : merged) {
    out.push_back(v);
    probs.push_back(v.second);
    total += v.second;
  }
  if (total <= 0) return fallback;
  const float inv = 1.0f / total;
  for (float& p : probs) p *= inv;
  purify_probs(probs.data(), static_cast<int>(probs.size()), purify_threshold_);
  for (size_t i = 0; i < out.size(); ++i) out[i].second = probs[i];
  return out;
}

std::vector<float> BlueprintPolicy::range_probs(const HandState& real, const Card* board,
                                                const Action& a) const {
  if (real.is_terminal()) throw std::invalid_argument("hand is over");
  static constexpr int kBoardLen[4] = {0, 3, 4, 5};
  const int nb = kBoardLen[real.street()];
  CardMask used = 0;
  for (int i = 0; i < nb; ++i) used |= card_bit(board[i]);
  const auto [n, ts] = impl_->locate(real);
  const Node& node = impl_->tree->node(n);
  const std::string want = a.str();
  std::vector<float> out(kNumCombos, 0.0f);
  const bool fallback = node.player == -1 || node.street != real.street();
  const bool passive_wanted = passive(real).str() == want;
  if (fallback) {
    if (!passive_wanted) return out;
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (!(used & (card_bit(c.c[0]) | card_bit(c.c[1])))) out[k] = 1.0f;
    }
    return out;
  }

  const std::vector<Action> mapped = impl_->real_actions(n, ts, real);
  std::map<std::string, int> group_id;
  std::vector<int> action_group(node.num_actions);
  for (int i = 0; i < node.num_actions; ++i) {
    const std::string s = mapped[i].str();
    auto [it, inserted] = group_id.emplace(s, static_cast<int>(group_id.size()));
    action_group[i] = it->second;
  }
  const auto want_it = group_id.find(want);
  if (want_it == group_id.end()) return out;
  const int ng = static_cast<int>(group_id.size());
  const int target_g = want_it->second;

  std::vector<float> group_probs(ng);
  std::vector<float> strat(node.num_actions);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    impl_->table.average_strategy_into(n, impl_->ca->bucket_unchecked(node.street, c.c, board),
                                       strat.data());
    std::fill(group_probs.begin(), group_probs.end(), 0.0f);
    float total = 0.0f;
    for (int i = 0; i < node.num_actions; ++i) {
      group_probs[action_group[i]] += strat[i];
      total += strat[i];
    }
    if (total > 0.0f) {
      const float inv = 1.0f / total;
      for (int g = 0; g < ng; ++g) group_probs[g] *= inv;
      purify_probs(group_probs.data(), ng, purify_threshold_);
      out[k] = group_probs[target_g];
    } else {
      out[k] = passive_wanted ? 1.0f : 0.0f;
    }
  }
  return out;
}

std::vector<float> BlueprintPolicy::translated_range_probs(const HandState& real, const Card* board,
                                                           const Action& a) const {
  if (real.is_terminal()) throw std::invalid_argument("hand is over");
  static constexpr int kBoardLen[4] = {0, 3, 4, 5};
  const int nb = kBoardLen[real.street()];
  CardMask used = 0;
  for (int i = 0; i < nb; ++i) used |= card_bit(board[i]);
  const auto [n, ts] = impl_->locate(real);
  const Node& node = impl_->tree->node(n);
  const bool fallback = node.player == -1 || node.street != real.street();
  const std::string want = a.str();
  if (fallback) {
    std::vector<float> out(kNumCombos, 0.0f);
    if (passive(real).str() == want) {
      for (int k = 0; k < kNumCombos; ++k) {
        const Combo& c = combos()[k];
        if (!(used & (card_bit(c.c[0]) | card_bit(c.c[1])))) out[k] = 1.0f;
      }
    }
    return out;
  }

  const std::vector<Action> mapped = impl_->real_actions(n, ts, real);
  bool on_tree = false;
  for (int i = 0; i < node.num_actions; ++i) {
    if (mapped[i].str() == want) {
      on_tree = true;
      break;
    }
  }
  if (on_tree) {
    std::map<std::string, int> group_id;
    std::vector<int> action_group(node.num_actions);
    for (int i = 0; i < node.num_actions; ++i) {
      const std::string s = mapped[i].str();
      auto [it, inserted] = group_id.emplace(s, static_cast<int>(group_id.size()));
      action_group[i] = it->second;
    }
    const int ng = static_cast<int>(group_id.size());
    const int target_g = group_id.at(want);
    const bool passive_wanted = passive(real).str() == want;
    std::vector<float> out(kNumCombos, 0.0f);
    std::vector<float> group_probs(ng);
    std::vector<float> strat(node.num_actions);
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
      impl_->table.average_strategy_into(n, impl_->ca->bucket_unchecked(node.street, c.c, board),
                                         strat.data());
      std::fill(group_probs.begin(), group_probs.end(), 0.0f);
      float total = 0.0f;
      for (int i = 0; i < node.num_actions; ++i) {
        group_probs[action_group[i]] += strat[i];
        total += strat[i];
      }
      if (total > 0.0f) {
        const float inv = 1.0f / total;
        for (int g = 0; g < ng; ++g) group_probs[g] *= inv;
        purify_probs(group_probs.data(), ng, purify_threshold_);
        out[k] = group_probs[target_g];
      } else {
        out[k] = passive_wanted ? 1.0f : 0.0f;
      }
    }
    return out;
  }
  if (a.kind != Action::Bet) return std::vector<float>(kNumCombos, 0.0f);

  int passive_i = -1, allin_i = -1;
  std::vector<std::pair<double, int>> bets;
  for (int i = 0; i < node.num_actions; ++i) {
    const Action& t = impl_->tree->action(n, i);
    if (t.kind == Action::Check || t.kind == Action::Call) {
      passive_i = i;
    } else if (t.kind == Action::Bet) {
      bets.emplace_back(fraction_of(ts, t.to), i);
      if (t.to == ts.legal().max_to) allin_i = i;
    }
  }

  int ia = -1, ib = -1;
  float wa = 0.0f, wb = 0.0f;
  if (bets.empty()) {
    if (passive_i < 0) return std::vector<float>(kNumCombos, 0.0f);
    ia = passive_i;
    wa = 1.0f;
  } else if (a.to == real.legal().max_to && allin_i >= 0) {
    ia = allin_i;
    wa = 1.0f;
  } else {
    std::sort(bets.begin(), bets.end());
    const double x = fraction_of(real, a.to);
    if (x <= bets.front().first) {
      ia = bets.front().second;
      wa = 1.0f;
    } else if (x >= bets.back().first) {
      ia = bets.back().second;
      wa = 1.0f;
    } else {
      for (size_t k = 0; k + 1 < bets.size(); ++k) {
        const auto [A, idx_a] = bets[k];
        const auto [B, idx_b] = bets[k + 1];
        if (x >= A && x <= B) {
          const double p = translate_low_prob(A, B, x);
          ia = idx_a;
          ib = idx_b;
          wa = static_cast<float>(p);
          wb = static_cast<float>(1.0 - p);
          break;
        }
      }
    }
  }

  std::vector<float> out(kNumCombos, 0.0f);
  std::vector<float> strat(node.num_actions);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    impl_->table.average_strategy_into(n, impl_->ca->bucket_unchecked(node.street, c.c, board),
                                       strat.data());
    purify_probs(strat.data(), node.num_actions, purify_threshold_);
    out[k] = wa * strat[ia] + (ib >= 0 ? wb * strat[ib] : 0.0f);
  }
  return out;
}

Action BlueprintPolicy::act(const HandState& real, const Card hole[2], const Card* board,
                            std::mt19937_64& rng) const {
  const auto probs = action_probs(real, hole, board);
  double r = std::uniform_real_distribution<double>(0, 1)(rng);
  for (const auto& [a, p] : probs)
    if ((r -= p) < 0) return a;
  return probs.back().first;
}

BlueprintInspection BlueprintPolicy::inspect(const HandState& real, const Card hole[2],
                                             const Card* board) const {
  if (real.is_terminal()) throw std::invalid_argument("hand is over");
  BlueprintInspection res;

  uint32_t n = impl_->tree->root();
  HandState ts, rs;
  for (const Action& a : history(real)) {
    if (impl_->tree->node(n).player == -1) break;
    const Node& node = impl_->tree->node(n);
    if (a.kind == Action::Bet) {
      std::vector<std::pair<double, int>> bets;
      int allin_i = -1;
      for (int i = 0; i < node.num_actions; ++i) {
        const Action& t = impl_->tree->action(n, i);
        if (t.kind == Action::Bet) {
          bets.emplace_back(fraction_of(ts, t.to), i);
          if (t.to == ts.legal().max_to) allin_i = i;
        }
      }
      const double x = fraction_of(rs, a.to);
      std::sort(bets.begin(), bets.end());
      bool exact = (a.to == rs.legal().max_to && allin_i >= 0);
      if (!exact) {
        for (const auto& [frac, _] : bets) {
          if (std::abs(frac - x) < 1e-4) {
            exact = true;
            break;
          }
        }
      }
      if (!exact && bets.size() >= 2 && x > bets.front().first && x < bets.back().first) {
        for (size_t k = 0; k + 1 < bets.size(); ++k) {
          const double A = bets[k].first, B = bets[k + 1].first;
          if (x >= A && x <= B) {
            const double p = translate_low_prob(A, B, x);
            OffTreeTranslationInfo info;
            info.triggered = true;
            info.real_token = a.str();
            info.real_frac = x;
            info.low_frac = A;
            info.low_to = bet_to_for_fraction(rs, A);
            info.low_prob = p;
            info.high_frac = B;
            info.high_to = bet_to_for_fraction(rs, B);
            info.high_prob = 1.0 - p;
            res.translation = std::move(info);
            break;
          }
        }
      }
    }
    const int i = impl_->map_child(n, ts, rs, a);
    ts.apply(impl_->tree->action(n, i));
    rs.apply(a);
    n = impl_->tree->child(n, i);
  }

  const Node& node = impl_->tree->node(n);
  res.node_id = n;
  res.fallback = (node.player == -1 || node.street != real.street());
  res.num_buckets = impl_->ca->num_buckets(real.street());
  res.bucket_id = impl_->ca->bucket(real.street(), hole, board);

  const std::vector<std::pair<Action, float>> fallback = {{passive(real), 1.0f}};
  if (res.fallback) {
    res.raw_probs = fallback;
    res.probs = fallback;
    return res;
  }

  const auto strat = impl_->table.average_strategy(n, res.bucket_id);
  const std::vector<Action> mapped = impl_->real_actions(n, ts, real);
  std::map<std::string, std::pair<Action, float>> merged;
  for (int i = 0; i < node.num_actions; ++i) {
    auto& slot = merged[mapped[i].str()];
    slot.first = mapped[i];
    slot.second += strat[i];
  }
  std::vector<float> raw_vec, pur_vec;
  float total = 0.0f;
  for (auto& [_, v] : merged) {
    res.raw_probs.push_back(v);
    res.probs.push_back(v);
    raw_vec.push_back(v.second);
    total += v.second;
  }
  if (total <= 0.0f) {
    res.raw_probs = fallback;
    res.probs = fallback;
    return res;
  }
  const float inv = 1.0f / total;
  for (float& p : raw_vec) p *= inv;
  pur_vec = raw_vec;
  purify_probs(pur_vec.data(), static_cast<int>(pur_vec.size()), purify_threshold_);
  for (size_t i = 0; i < res.probs.size(); ++i) {
    res.raw_probs[i].second = raw_vec[i];
    res.probs[i].second = pur_vec[i];
  }
  return res;
}

std::vector<ActionRolloutStats> BlueprintPolicy::rollout_action_evs(
    const HandState& real, const Card hole[2], const Card* board,
    const std::vector<float>& opp_range, int num_rollouts, uint64_t seed) const {
  if (real.is_terminal()) throw std::invalid_argument("hand is over");
  if (num_rollouts < 1) num_rollouts = 1;

  static constexpr int kBoardLen[4] = {0, 3, 4, 5};
  const int nb = kBoardLen[real.street()];
  CardMask used = card_bit(hole[0]) | card_bit(hole[1]);
  for (int i = 0; i < nb; ++i) used |= card_bit(board[i]);

  std::vector<int> live_combos;
  std::vector<double> cdf;
  double total_w = 0.0;
  const bool has_range = (opp_range.size() == kNumCombos);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    const double w = has_range ? static_cast<double>(opp_range[k]) : 1.0;
    if (w <= 0.0) continue;
    total_w += w;
    live_combos.push_back(k);
    cdf.push_back(total_w);
  }
  if (live_combos.empty()) {
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
      total_w += 1.0;
      live_combos.push_back(k);
      cdf.push_back(total_w);
    }
  }

  const Seat bot_seat = real.to_act();
  const int base_committed = real.committed(bot_seat);
  const double bb = static_cast<double>(real.config().bb);
  const auto probs = action_probs(real, hole, board);

  std::mt19937_64 rng(seed);
  std::vector<ActionRolloutStats> out;
  out.reserve(probs.size());

  for (const auto& [act_opt, _] : probs) {
    ActionRolloutStats st_out;
    st_out.action = act_opt;
    if (act_opt.kind == Action::Fold) {
      out.push_back(st_out);
      continue;
    }

    double sum_ev_chips = 0.0;
    double sum_fold_wins = 0.0;
    double sum_sd_wins = 0.0;

    for (int r = 0; r < num_rollouts; ++r) {
      const double u = std::uniform_real_distribution<double>(0.0, total_w)(rng);
      auto it = std::lower_bound(cdf.begin(), cdf.end(), u);
      const size_t idx = std::min(live_combos.size() - 1, static_cast<size_t>(it - cdf.begin()));
      const Combo& opp_c = combos()[live_combos[idx]];
      const Card opp_hole[2] = {opp_c.c[0], opp_c.c[1]};

      Card full_board[5] = {};
      for (int i = 0; i < nb; ++i) full_board[i] = board[i];
      CardMask deal_used = used | card_bit(opp_hole[0]) | card_bit(opp_hole[1]);
      std::vector<Card> deck;
      deck.reserve(52);
      for (int c = 0; c < kNumCards; ++c) {
        if (!(deal_used & card_bit(c))) deck.push_back(static_cast<Card>(c));
      }
      for (int i = nb; i < 5; ++i) {
        const size_t pick = std::uniform_int_distribution<size_t>(0, deck.size() - 1)(rng);
        full_board[i] = deck[pick];
        deck[pick] = deck.back();
        deck.pop_back();
      }

      HandState sim = real;
      sim.apply(act_opt);
      while (!sim.is_terminal()) {
        const Seat s = sim.to_act();
        const Card* h_ptr = (s == bot_seat) ? hole : opp_hole;
        const Card* b_ptr = kBoardLen[sim.street()] > 0 ? full_board : nullptr;
        sim.apply(act(sim, h_ptr, b_ptr, rng));
      }

      const int net = sim.net_chips(bot_seat, hole, opp_hole, full_board);
      sum_ev_chips += static_cast<double>(net + base_committed);
      if (sim.ended_by_fold()) {
        if (net > 0) sum_fold_wins += 1.0;
      } else {
        if (net > 0) sum_sd_wins += 1.0;
        else if (net == 0) sum_sd_wins += 0.5;
      }
    }

    st_out.ev_bb = (sum_ev_chips / num_rollouts) / bb;
    st_out.fold_eq_pct = (sum_fold_wins / num_rollouts) * 100.0;
    st_out.showdown_eq_pct = (sum_sd_wins / num_rollouts) * 100.0;
    st_out.win_pct = st_out.fold_eq_pct + st_out.showdown_eq_pct;
    out.push_back(st_out);
  }

  return out;
}

uint16_t BlueprintPolicy::river_bucket(const Card hole[2], const Card board[5]) const {
  return impl_->ca->bucket(3, hole, board);
}

uint16_t BlueprintPolicy::river_bucket_unchecked(const Card hole[2], const Card board[5]) const {
  return impl_->ca->bucket_unchecked(3, hole, board);
}

uint16_t BlueprintPolicy::turn_bucket_unchecked(const Card hole[2], const Card board[4]) const {
  return impl_->ca->bucket_unchecked(2, hole, board);
}

const void* BlueprintPolicy::abstraction_identity() const { return impl_->ca.get(); }

std::vector<BlueprintRiverNode> BlueprintPolicy::river_subtree(const HandState& real) const {
  if (real.street() != 3 || real.is_terminal())
    throw std::invalid_argument("river_subtree requires a live river state");
  const auto [root_n, root_ts] = impl_->locate(real);
  std::vector<BlueprintRiverNode> nodes;
  auto build = [&](auto& self, uint32_t bp_n, const HandState& ts_cur, HandState rs_cur) -> int {
    const int id = static_cast<int>(nodes.size());
    nodes.emplace_back();
    if (rs_cur.is_terminal()) {
      nodes[id].contrib[0] = rs_cur.committed(Seat::BigBlind);
      nodes[id].contrib[1] = rs_cur.committed(Seat::SmallBlind);
      if (rs_cur.ended_by_fold())
        nodes[id].folder = rs_cur.committed(Seat::BigBlind) < rs_cur.committed(Seat::SmallBlind) ? 0 : 1;
      return id;
    }
    const Node& bnode = impl_->tree->node(bp_n);
    if (bnode.player == -1 || bnode.street != 3) {
      while (!rs_cur.is_terminal()) rs_cur.apply(passive(rs_cur));
      nodes[id].contrib[0] = rs_cur.committed(Seat::BigBlind);
      nodes[id].contrib[1] = rs_cur.committed(Seat::SmallBlind);
      return id;
    }
    nodes[id].contrib[0] = rs_cur.committed(Seat::BigBlind);
    nodes[id].contrib[1] = rs_cur.committed(Seat::SmallBlind);
    nodes[id].player = static_cast<int>(rs_cur.to_act());
    nodes[id].bp_node = bp_n;
    const std::vector<Action> mapped = impl_->real_actions(bp_n, ts_cur, rs_cur);
    nodes[id].children.reserve(bnode.num_actions);
    nodes[id].action_kinds.reserve(bnode.num_actions);
    for (int i = 0; i < bnode.num_actions; ++i) {
      HandState ts_next = ts_cur;
      const Action& ta = impl_->tree->action(bp_n, i);
      ts_next.apply(ta);
      HandState rs_next = rs_cur;
      rs_next.apply(mapped[i]);
      const int child = self(self, impl_->tree->child(bp_n, i), ts_next, std::move(rs_next));
      nodes[id].children.push_back(child);
      nodes[id].action_kinds.push_back(ta.kind);
    }
    return id;
  };
  build(build, root_n, root_ts, real);
  return nodes;
}

std::vector<BlueprintRiverNode> BlueprintPolicy::turn_subtree(const HandState& real) const {
  if (real.street() != 2 || real.is_terminal())
    throw std::invalid_argument("turn_subtree requires a live turn state");
  const auto [root_n, root_ts] = impl_->locate(real);
  std::vector<BlueprintRiverNode> nodes;
  auto build = [&](auto& self, uint32_t bp_n, const HandState& ts_cur, HandState rs_cur) -> int {
    const int id = static_cast<int>(nodes.size());
    nodes.emplace_back();
    if (rs_cur.is_terminal()) {
      nodes[id].contrib[0] = rs_cur.committed(Seat::BigBlind);
      nodes[id].contrib[1] = rs_cur.committed(Seat::SmallBlind);
      if (rs_cur.ended_by_fold())
        nodes[id].folder = rs_cur.committed(Seat::BigBlind) < rs_cur.committed(Seat::SmallBlind) ? 0 : 1;
      return id;
    }
    const Node& bnode = impl_->tree->node(bp_n);
    if (bnode.player == -1 || bnode.street != 2 || rs_cur.street() != 2) {
      while (!rs_cur.is_terminal()) rs_cur.apply(passive(rs_cur));
      nodes[id].contrib[0] = rs_cur.committed(Seat::BigBlind);
      nodes[id].contrib[1] = rs_cur.committed(Seat::SmallBlind);
      return id;
    }
    nodes[id].contrib[0] = rs_cur.committed(Seat::BigBlind);
    nodes[id].contrib[1] = rs_cur.committed(Seat::SmallBlind);
    nodes[id].player = static_cast<int>(rs_cur.to_act());
    nodes[id].bp_node = bp_n;
    const std::vector<Action> mapped = impl_->real_actions(bp_n, ts_cur, rs_cur);
    nodes[id].children.reserve(bnode.num_actions);
    nodes[id].action_kinds.reserve(bnode.num_actions);
    for (int i = 0; i < bnode.num_actions; ++i) {
      HandState ts_next = ts_cur;
      const Action& ta = impl_->tree->action(bp_n, i);
      ts_next.apply(ta);
      HandState rs_next = rs_cur;
      rs_next.apply(mapped[i]);
      const int child = self(self, impl_->tree->child(bp_n, i), ts_next, std::move(rs_next));
      nodes[id].children.push_back(child);
      nodes[id].action_kinds.push_back(ta.kind);
    }
    return id;
  };
  build(build, root_n, root_ts, real);
  return nodes;
}

void BlueprintPolicy::average_strategy_into(uint32_t bp_node, uint16_t bucket, float* out) const {
  impl_->table.average_strategy_into(bp_node, bucket, out);
  purify_probs(out, impl_->tree->node(bp_node).num_actions, purify_threshold_);
}

}  // namespace pk
