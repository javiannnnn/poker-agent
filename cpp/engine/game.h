#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/cards.h"

namespace pk {

struct GameConfig {
  int sb = 50;
  int bb = 100;
  int stack = 20000;
};

enum class Seat : int { BigBlind = 0, SmallBlind = 1 };
inline Seat other(Seat s) { return s == Seat::BigBlind ? Seat::SmallBlind : Seat::BigBlind; }

struct Action {
  enum Kind { Fold, Check, Call, Bet } kind;
  int to = 0;  // Bet only: actor's total chips on the current street after the bet.

  std::string str() const;
  static std::optional<Action> parse(std::string_view token);
};

struct LegalActions {
  bool fold = false, check = false, call = false;
  int call_amount = 0;
  bool bet = false;
  int min_to = 0, max_to = 0;
};

// Heads-up no-limit hold'em betting state (no cards). Streets 0..3 = preflop..river.
class HandState {
 public:
  explicit HandState(GameConfig cfg = {});

  // Returns false (state unchanged, *err set) if the action is illegal.
  bool apply(const Action& a, std::string* err = nullptr);
  LegalActions legal() const;

  Seat to_act() const { return to_act_; }
  int street() const { return street_; }
  bool is_terminal() const { return terminal_; }
  bool ended_by_fold() const { return folder_.has_value(); }
  bool needs_runout() const { return terminal_ && !folder_ && street_ < 3; }
  bool street_has_actions() const { return !history_[street_].empty(); }

  int committed(Seat s) const { return total_[idx(s)]; }
  int street_committed(Seat s) const { return street_c_[idx(s)]; }
  int pot() const { return total_[0] + total_[1]; }
  const GameConfig& config() const { return cfg_; }

  std::string action_string() const;

  // Net chips for `hero` in a terminal hand. Cards are ignored (may be null) on a fold.
  int net_chips(Seat hero, const Card hero_hole[2], const Card villain_hole[2],
                const Card board[5]) const;

 private:
  static int idx(Seat s) { return static_cast<int>(s); }
  int remaining(Seat s) const { return cfg_.stack - total_[idx(s)]; }
  int street_max() const { return std::max(street_c_[0], street_c_[1]); }
  void put_in(Seat s, int street_to);
  void end_round();

  GameConfig cfg_;
  int street_ = 0;
  int total_[2] = {};
  int street_c_[2] = {};
  bool acted_[2] = {};
  int last_increment_ = 0;
  Seat to_act_ = Seat::SmallBlind;
  bool terminal_ = false;
  std::optional<Seat> folder_;
  std::vector<Action> history_[4];
};

std::optional<HandState> parse_action_string(std::string_view s, GameConfig cfg = {},
                                             std::string* err = nullptr);

}  // namespace pk
