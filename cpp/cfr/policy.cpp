#include "cfr/policy.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

#include "abstraction/card_abstraction.h"
#include "cfr/checkpoint.h"
#include "cfr/dealer.h"
#include "cfr/mccfr.h"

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

}  // namespace

double translate_low_prob(double A, double B, double x) {
  if (x <= A) return 1.0;
  if (x >= B) return 0.0;
  return ((B - x) * (1 + A)) / ((B - A) * (1 + x));
}

struct BlueprintPolicy::Impl {
  CardAbstraction ca;
  HunlDealer dealer;
  BettingTree tree;
  MccfrTrainer trainer;

  Impl(CardAbstraction a, const BettingAbstraction& ba)
      : ca(std::move(a)), dealer(HunlDealer::from_abstraction(ca)), tree(BettingTree::build(ba)),
        trainer(tree, dealer, MccfrConfig{}) {}

  // Index of the tree child at node n (tree state ts) that real action `a` (in real
  // state rs) maps to.
  int map_child(uint32_t n, const HandState& ts, const HandState& rs, const Action& a) const {
    const Node& node = tree.node(n);
    int passive_i = -1, fold_i = -1;
    std::vector<std::pair<double, int>> bets;  // (fraction in tree state, child index)
    int allin_i = -1;
    for (int i = 0; i < node.num_actions; ++i) {
      const Action& t = tree.action(n, i);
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
    const Node& node = tree.node(n);
    const LegalActions la = real.legal();
    std::vector<Action> out;
    for (int i = 0; i < node.num_actions; ++i) {
      const Action& t = tree.action(n, i);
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
    uint32_t n = tree.root();
    HandState ts, rs;
    for (const Action& a : history(real)) {
      if (tree.node(n).player == -1) break;
      const int i = map_child(n, ts, rs, a);
      ts.apply(tree.action(n, i));
      rs.apply(a);
      n = tree.child(n, i);
    }
    return {n, ts};
  }
};

BlueprintPolicy::BlueprintPolicy(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
BlueprintPolicy::BlueprintPolicy(BlueprintPolicy&&) noexcept = default;
BlueprintPolicy::~BlueprintPolicy() = default;

BlueprintPolicy BlueprintPolicy::load(const fs::path& blueprint_dir, const fs::path& abstraction_dir,
                                      const BettingAbstraction& betting) {
  auto impl = std::make_unique<Impl>(CardAbstraction::load(abstraction_dir), betting);
  load_checkpoint(blueprint_dir / "checkpoint.bin", impl->trainer, impl->tree,
                  read_file(abstraction_dir / "meta.json"));
  impl->trainer.release_regrets();  // playing only needs the average strategy
  return BlueprintPolicy(std::move(impl));
}

uint32_t BlueprintPolicy::locate(const HandState& real) const { return impl_->locate(real).first; }

size_t BlueprintPolicy::strategy_bytes() const { return impl_->trainer.memory_bytes(); }

const Node& BlueprintPolicy::node(uint32_t n) const { return impl_->tree.node(n); }

std::vector<std::pair<Action, float>> BlueprintPolicy::action_probs(const HandState& real,
                                                                    const Card hole[2],
                                                                    const Card* board) const {
  if (real.is_terminal()) throw std::invalid_argument("hand is over");
  const auto [n, ts] = impl_->locate(real);
  const Node& node = impl_->tree.node(n);
  const std::vector<std::pair<Action, float>> fallback = {{passive(real), 1.0f}};
  if (node.player == -1 || node.street != real.street()) return fallback;

  const auto strat = impl_->trainer.average_strategy(n, impl_->ca.bucket(node.street, hole, board));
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
  const Node& node = impl_->tree.node(n);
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
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    const auto strat = impl_->trainer.average_strategy(n, impl_->ca.bucket(node.street, c.c, board));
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
  const Node& node = impl_->tree.node(n);
  const bool fallback = node.player == -1 || node.street != real.street();
  if (fallback) return range_probs(real, board, a);

  const std::vector<Action> mapped = impl_->real_actions(n, ts, real);
  const std::string want = a.str();
  for (int i = 0; i < node.num_actions; ++i) {
    if (mapped[i].str() == want) return range_probs(real, board, a);
  }
  if (a.kind != Action::Bet) return std::vector<float>(kNumCombos, 0.0f);

  int passive_i = -1, allin_i = -1;
  std::vector<std::pair<double, int>> bets;
  for (int i = 0; i < node.num_actions; ++i) {
    const Action& t = impl_->tree.action(n, i);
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
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    auto strat = impl_->trainer.average_strategy(n, impl_->ca.bucket(node.street, c.c, board));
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

}  // namespace pk
