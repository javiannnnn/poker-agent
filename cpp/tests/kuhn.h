#pragma once
// Kuhn poker expressed as a BettingTree + Dealer, for validating MCCFR.
// Cards J,Q,K = buckets 0,1,2; antes 1; one bet of 1; player 0 acts first.

#include <array>
#include <random>

#include "cfr/betting.h"
#include "cfr/dealer.h"
#include "cfr/mccfr.h"

namespace pk::kuhn {

inline Node decision(int player, uint32_t first_child) {
  Node n;
  n.player = static_cast<int8_t>(player);
  n.first_child = first_child;
  n.num_actions = 2;
  return n;
}

inline Node terminal(int c0, int c1, int folder = -1) {
  Node n;
  n.contrib[0] = c0;
  n.contrib[1] = c1;
  n.fold_terminal = folder >= 0;
  n.folder = static_cast<int8_t>(folder);
  return n;
}

// 0: P0 [check->1, bet->2]; 1: P1 [check->3, bet->4]; 2: P1 [fold->5, call->6];
// 4: P0 [fold->7, call->8].
inline BettingTree build_tree() {
  const Action k{Action::Check}, b{Action::Bet, 1}, f{Action::Fold}, c{Action::Call};
  std::vector<Node> nodes = {decision(0, 1), decision(1, 3), decision(1, 5), terminal(1, 1),
                             decision(0, 7), terminal(2, 1, 1), terminal(2, 2),
                             terminal(1, 2, 0), terminal(2, 2)};
  std::vector<Action> acts = {k, k, b, k, b, f, c, f, c};
  return BettingTree::from_nodes(std::move(nodes), std::move(acts));
}

class Dealer : public pk::Dealer {
 public:
  int num_buckets(int street) const override { return street == 0 ? 3 : 1; }
  Deal deal(std::mt19937_64& rng) const override {
    const int c0 = std::uniform_int_distribution<int>(0, 2)(rng);
    const int c1 = (c0 + 1 + std::uniform_int_distribution<int>(0, 1)(rng)) % 3;
    Deal d{};
    d.bucket[0][0] = static_cast<uint16_t>(c0);
    d.bucket[1][0] = static_cast<uint16_t>(c1);
    d.showdown = c0 > c1 ? 1 : -1;
    return d;
  }
};

// Utility to `p` at terminal `n` when p holds card cp and the opponent co.
inline double utility(const Node& n, int p, int cp, int co) {
  if (n.fold_terminal) return n.folder == p ? -n.contrib[p] : n.contrib[1 - p];
  return cp > co ? n.contrib[1 - p] : -n.contrib[p];
}

// Sum over opponent cards o of reach[o] * value to p, with p best-responding.
inline double br_value(const BettingTree& t, const MccfrTrainer& tr, uint32_t n, int p, int cp,
                       std::array<double, 3> reach) {
  const Node& node = t.node(n);
  if (node.player == -1) {
    double v = 0;
    for (int o = 0; o < 3; ++o) v += reach[o] * utility(node, p, cp, o);
    return v;
  }
  if (node.player == p) {
    double best = -1e18;
    for (int a = 0; a < node.num_actions; ++a)
      best = std::max(best, br_value(t, tr, t.child(n, a), p, cp, reach));
    return best;
  }
  double v = 0;
  for (int a = 0; a < node.num_actions; ++a) {
    std::array<double, 3> r = reach;
    for (int o = 0; o < 3; ++o)
      if (r[o] > 0) r[o] *= tr.average_strategy(n, static_cast<uint16_t>(o))[a];
    v += br_value(t, tr, t.child(n, a), p, cp, r);
  }
  return v;
}

// Mean of both players' best-response values against the average strategy.
inline double exploitability(const BettingTree& t, const MccfrTrainer& tr) {
  double total = 0;
  for (int p = 0; p < 2; ++p)
    for (int c = 0; c < 3; ++c) {
      std::array<double, 3> reach{};
      for (int o = 0; o < 3; ++o) reach[o] = o == c ? 0.0 : 1.0 / 6.0;
      total += br_value(t, tr, t.root(), p, c, reach);
    }
  return total / 2;
}

// Expected value to player 0 when both play the average strategy.
inline double value_p0(const BettingTree& t, const MccfrTrainer& tr) {
  std::function<double(uint32_t, int, int)> ev = [&](uint32_t n, int c0, int c1) -> double {
    const Node& node = t.node(n);
    if (node.player == -1) return utility(node, 0, c0, c1);
    const auto s = tr.average_strategy(n, static_cast<uint16_t>(node.player == 0 ? c0 : c1));
    double v = 0;
    for (int a = 0; a < node.num_actions; ++a) v += s[a] * ev(t.child(n, a), c0, c1);
    return v;
  };
  double v = 0;
  for (int c0 = 0; c0 < 3; ++c0)
    for (int c1 = 0; c1 < 3; ++c1)
      if (c0 != c1) v += ev(t.root(), c0, c1) / 6.0;
  return v;
}

}  // namespace pk::kuhn
