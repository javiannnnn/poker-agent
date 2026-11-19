#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/game.h"

namespace pk {

// Pot-fraction bet sizes per street: raise_to = street_max + f * (pot + call).
struct BettingAbstraction {
  std::string name;
  std::array<std::vector<double>, 4> first_bet, raise;
  std::array<int, 4> max_raises;  // counts every voluntary bet/raise incl. all-in

  static BettingAbstraction preset(std::string_view name);
};

// Legal abstract actions in fixed order: fold, check/call, bets ascending (all-in last).
std::vector<Action> abstract_actions(const HandState& st, const BettingAbstraction& ba,
                                     int raises_this_street);

// Real raise-to amount for pot fraction f in state st (clamped; near-all-in -> all-in).
int bet_to_for_fraction(const HandState& st, double f);

struct Node {
  int8_t player = -1;  // seat to act (0 = BB, 1 = SB), -1 = terminal
  uint8_t street = 0;
  bool fold_terminal = false;
  int8_t folder = -1;
  int32_t contrib[2] = {0, 0};  // indexed by seat
  uint32_t first_child = 0;
  uint8_t num_actions = 0;
  uint32_t infoset_offset = 0;  // assigned by the trainer
};

class BettingTree {
 public:
  static BettingTree build(const BettingAbstraction& ba, GameConfig cfg = {});
  // nodes[0] is the root; actions[i] is the action leading to node i (root's unused).
  static BettingTree from_nodes(std::vector<Node> nodes, std::vector<Action> actions);

  const Node& node(uint32_t n) const { return nodes_[n]; }
  Node& mutable_node(uint32_t n) { return nodes_[n]; }
  uint32_t root() const { return 0; }
  size_t num_nodes() const { return nodes_.size(); }
  const Action& action(uint32_t n, int i) const { return actions_[nodes_[n].first_child + i]; }
  uint32_t child(uint32_t n, int i) const { return nodes_[n].first_child + i; }
  uint64_t fingerprint() const;
  std::string action_string(uint32_t n) const;

 private:
  void link_parents();
  std::vector<Node> nodes_;
  std::vector<Action> actions_;
  std::vector<uint32_t> parent_;
};

}  // namespace pk
