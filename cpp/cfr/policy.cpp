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
  float total = 0;
  for (auto& [_, v] : merged) out.push_back(v), total += v.second;
  if (total <= 0) return fallback;
  for (auto& [_, p] : out) p /= total;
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
  const std::vector<Action> mapped = fallback ? std::vector<Action>{} : impl_->real_actions(n, ts, real);
  std::vector<int> hits;  // tree children that become `a` in the real game
  for (int i = 0; i < static_cast<int>(mapped.size()); ++i)
    if (mapped[i].str() == want) hits.push_back(i);
  const bool passive_wanted = passive(real).str() == want;
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    if (fallback) {
      out[k] = passive_wanted ? 1.0f : 0.0f;
      continue;
    }
    const auto strat = impl_->trainer.average_strategy(n, impl_->ca.bucket(node.street, c.c, board));
    float total = 0, hit = 0;
    for (int i = 0; i < node.num_actions; ++i) total += strat[i];
    for (int i : hits) hit += strat[i];
    out[k] = total > 0 ? hit / total : (passive_wanted ? 1.0f : 0.0f);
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
