#include "cfr/betting.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace pk {

BettingAbstraction BettingAbstraction::preset(std::string_view name) {
  BettingAbstraction ba;
  ba.name = std::string(name);
  if (name == "tiny") {
    for (int s = 0; s < 4; ++s) ba.first_bet[s] = {1.0}, ba.raise[s] = {1.0};
    ba.max_raises = {2, 2, 2, 2};
  } else if (name == "small") {
    ba.first_bet[0] = {0.5, 1.0};
    ba.raise[0] = {1.0};
    for (int s = 1; s < 4; ++s) ba.first_bet[s] = {0.33, 0.75, 1.25}, ba.raise[s] = {1.0};
    ba.max_raises = {3, 2, 2, 2};
  } else if (name == "medium") {
    ba.first_bet[0] = {0.5, 1.0, 2.0};
    ba.raise[0] = {0.75, 1.5};
    for (int s = 1; s < 4; ++s) ba.first_bet[s] = {0.33, 0.66, 1.0, 1.5}, ba.raise[s] = {0.75, 1.5};
    ba.max_raises = {4, 3, 3, 3};
  } else if (name == "large") {
    ba.first_bet[0] = {0.5, 1.0, 1.5, 2.5};
    ba.raise[0] = {0.5, 1.0, 1.75};
    ba.first_bet[1] = {0.25, 0.5, 0.75, 1.25, 2.0};
    ba.raise[1] = {0.66, 1.25};
    for (int s = 2; s < 4; ++s)
      ba.first_bet[s] = {0.33, 0.66, 1.0, 1.5, 2.0}, ba.raise[s] = {0.75, 1.5};
    ba.max_raises = {4, 3, 3, 3};
  } else if (name == "large_lean") {
    ba.first_bet[0] = {0.5, 1.0, 1.5, 2.5};
    ba.raise[0] = {0.5, 1.0, 1.75};
    ba.first_bet[1] = {0.25, 0.5, 0.75, 1.25, 2.0};
    ba.raise[1] = {0.66, 1.25};
    ba.first_bet[2] = {0.33, 0.66, 1.0, 1.5, 2.0};
    ba.raise[2] = {0.75, 1.5};
    ba.first_bet[3] = {0.5, 1.0, 1.5};
    ba.raise[3] = {1.0};
    ba.max_raises = {4, 3, 3, 2};
  } else {
    throw std::invalid_argument("unknown betting preset: " + std::string(name));
  }
  return ba;
}

int bet_to_for_fraction(const HandState& st, double f) {
  const LegalActions la = st.legal();
  const int street_max = st.street_committed(st.to_act()) + la.call_amount;
  int to = static_cast<int>(std::lround(street_max + f * (st.pot() + la.call_amount)));
  to = std::clamp(to, la.min_to, la.max_to);
  if (to >= 0.85 * la.max_to) to = la.max_to;
  return to;
}

std::vector<Action> abstract_actions(const HandState& st, const BettingAbstraction& ba,
                                     int raises_this_street) {
  std::vector<Action> out;
  if (st.is_terminal()) return out;
  const LegalActions la = st.legal();
  if (la.fold) out.push_back({Action::Fold});
  if (la.check) out.push_back({Action::Check});
  else if (la.call) out.push_back({Action::Call});
  const int s = st.street();
  if (la.bet) {
    // At the raise cap only all-in remains, so over-cap real raises have a tree analogue.
    std::vector<int> sizes;
    if (raises_this_street < ba.max_raises[s]) {
      const auto& fracs = raises_this_street == 0 ? ba.first_bet[s] : ba.raise[s];
      for (double f : fracs) sizes.push_back(bet_to_for_fraction(st, f));
    }
    sizes.push_back(la.max_to);
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    for (int to : sizes) out.push_back({Action::Bet, to});
  }
  return out;
}

namespace {
struct Builder {
  const BettingAbstraction& ba;
  std::vector<Node>& nodes;
  std::vector<Action>& actions;

  // `mover` = seat that made the action leading here (-1 at the root).
  void fill(uint32_t idx, const HandState& st, int raises, int8_t mover) {
    Node n;
    n.street = static_cast<uint8_t>(st.street());
    n.contrib[0] = st.committed(Seat::BigBlind);
    n.contrib[1] = st.committed(Seat::SmallBlind);
    if (st.is_terminal()) {
      n.fold_terminal = st.ended_by_fold();
      if (n.fold_terminal) n.folder = mover;
      nodes[idx] = n;
      return;
    }
    n.player = static_cast<int8_t>(st.to_act());
    const auto acts = abstract_actions(st, ba, raises);
    if (acts.size() > 255) throw std::logic_error("too many actions");
    n.num_actions = static_cast<uint8_t>(acts.size());
    n.first_child = static_cast<uint32_t>(nodes.size());
    nodes[idx] = n;
    nodes.resize(nodes.size() + acts.size());
    actions.resize(nodes.size());
    for (size_t i = 0; i < acts.size(); ++i) {
      HandState next = st;
      next.apply(acts[i]);
      actions[n.first_child + i] = acts[i];
      const int r = next.street() != st.street() ? 0 : raises + (acts[i].kind == Action::Bet);
      fill(n.first_child + static_cast<uint32_t>(i), next, r, n.player);
    }
  }
};
}  // namespace

BettingTree BettingTree::build(const BettingAbstraction& ba, GameConfig cfg) {
  BettingTree t;
  t.nodes_.resize(1);
  t.actions_.resize(1, Action{Action::Check});
  Builder{ba, t.nodes_, t.actions_}.fill(0, HandState(cfg), 0, -1);
  t.link_parents();
  return t;
}

BettingTree BettingTree::from_nodes(std::vector<Node> nodes, std::vector<Action> actions) {
  if (nodes.size() != actions.size()) throw std::invalid_argument("nodes/actions size mismatch");
  BettingTree t;
  t.nodes_ = std::move(nodes);
  t.actions_ = std::move(actions);
  t.link_parents();
  return t;
}

void BettingTree::link_parents() {
  parent_.assign(nodes_.size(), 0);
  for (uint32_t n = 0; n < nodes_.size(); ++n)
    for (int i = 0; i < nodes_[n].num_actions; ++i) parent_[nodes_[n].first_child + i] = n;
}

uint64_t BettingTree::fingerprint() const {
  uint64_t h = 1469598103934665603ull;
  auto mix = [&](int64_t v) {
    for (int b = 0; b < 8; ++b) {
      h ^= static_cast<uint8_t>(v >> (8 * b));
      h *= 1099511628211ull;
    }
  };
  for (size_t i = 0; i < nodes_.size(); ++i) {
    const Node& n = nodes_[i];
    mix(n.player), mix(n.street), mix(n.fold_terminal), mix(n.folder);
    mix(n.contrib[0]), mix(n.contrib[1]), mix(n.first_child), mix(n.num_actions);
    mix(actions_[i].kind), mix(actions_[i].to);
  }
  return h;
}

std::string BettingTree::action_string(uint32_t n) const {
  std::vector<Action> path;
  for (uint32_t cur = n; cur != root(); cur = parent_[cur]) path.push_back(actions_[cur]);
  HandState st;
  for (auto it = path.rbegin(); it != path.rend(); ++it) st.apply(*it);
  return st.action_string();
}

}  // namespace pk
