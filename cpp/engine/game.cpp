#include "engine/game.h"

#include <algorithm>
#include <cctype>
#include <charconv>

#include "engine/eval.h"

namespace pk {

std::string Action::str() const {
  switch (kind) {
    case Fold: return "f";
    case Check: return "k";
    case Call: return "c";
    case Bet: return "b" + std::to_string(to);
  }
  return "?";
}

std::optional<Action> Action::parse(std::string_view t) {
  if (t == "f") return Action{Fold};
  if (t == "k") return Action{Check};
  if (t == "c") return Action{Call};
  if (t.size() < 2 || t[0] != 'b') return std::nullopt;
  int to = 0;
  auto [p, ec] = std::from_chars(t.data() + 1, t.data() + t.size(), to);
  if (ec != std::errc() || p != t.data() + t.size()) return std::nullopt;
  return Action{Bet, to};
}

HandState::HandState(GameConfig cfg) : cfg_(cfg) {
  street_c_[idx(Seat::SmallBlind)] = total_[idx(Seat::SmallBlind)] = cfg_.sb;
  street_c_[idx(Seat::BigBlind)] = total_[idx(Seat::BigBlind)] = cfg_.bb;
  last_increment_ = cfg_.bb;
}

LegalActions HandState::legal() const {
  LegalActions la;
  if (terminal_) return la;
  const Seat me = to_act_;
  const int facing = street_max() - street_c_[idx(me)];
  la.fold = facing > 0;
  la.check = facing == 0;
  la.call = facing > 0;
  la.call_amount = std::min(facing, remaining(me));
  la.max_to = cfg_.stack - (total_[idx(me)] - street_c_[idx(me)]);
  la.bet = remaining(me) > facing && remaining(other(me)) > 0;
  if (la.bet) la.min_to = std::min(street_max() + std::max(last_increment_, cfg_.bb), la.max_to);
  else la.max_to = 0;
  return la;
}

void HandState::put_in(Seat s, int street_to) {
  total_[idx(s)] += street_to - street_c_[idx(s)];
  street_c_[idx(s)] = street_to;
}

bool HandState::apply(const Action& a, std::string* err) {
  auto fail = [&](std::string msg) {
    if (err) *err = std::move(msg);
    return false;
  };
  if (terminal_) return fail("hand is over");
  const LegalActions la = legal();
  const Seat me = to_act_;
  switch (a.kind) {
    case Action::Fold:
      if (!la.fold) return fail("illegal fold: not facing a bet");
      folder_ = me;
      terminal_ = true;
      break;
    case Action::Check:
      if (!la.check) return fail("illegal check: facing a bet");
      acted_[idx(me)] = true;
      break;
    case Action::Call:
      if (!la.call) return fail("illegal call: nothing to call");
      put_in(me, street_c_[idx(me)] + la.call_amount);
      acted_[idx(me)] = true;
      break;
    case Action::Bet:
      if (!la.bet) return fail("illegal bet: betting closed");
      if (a.to < la.min_to || a.to > la.max_to)
        return fail("illegal bet size " + std::to_string(a.to) + ", allowed " +
                    std::to_string(la.min_to) + ".." + std::to_string(la.max_to));
      last_increment_ = std::max(last_increment_, a.to - street_max());
      put_in(me, a.to);
      acted_[idx(me)] = true;
      acted_[idx(other(me))] = false;
      break;
  }
  history_[street_].push_back(a);
  if (terminal_) return true;
  to_act_ = other(me);
  if (acted_[0] && acted_[1] && street_c_[0] == street_c_[1]) end_round();
  return true;
}

void HandState::end_round() {
  const bool all_in = remaining(Seat::BigBlind) == 0 || remaining(Seat::SmallBlind) == 0;
  if (street_ == 3 || all_in) {
    terminal_ = true;
    return;
  }
  ++street_;
  street_c_[0] = street_c_[1] = 0;
  acted_[0] = acted_[1] = false;
  last_increment_ = cfg_.bb;
  to_act_ = Seat::BigBlind;
}

std::string HandState::action_string() const {
  std::string out;
  for (int s = 0; s <= street_; ++s) {
    if (s > 0) out += '/';
    for (const Action& a : history_[s]) out += a.str();
  }
  return out;
}

int HandState::net_chips(Seat hero, const Card hero_hole[2], const Card villain_hole[2],
                         const Card board[5]) const {
  const Seat villain = other(hero);
  if (folder_) return *folder_ == hero ? -committed(hero) : committed(villain);
  Card h[7], v[7];
  for (int i = 0; i < 5; ++i) h[i] = v[i] = board[i];
  h[5] = hero_hole[0], h[6] = hero_hole[1];
  v[5] = villain_hole[0], v[6] = villain_hole[1];
  const HandRank hr = eval7(h), vr = eval7(v);
  if (hr > vr) return committed(villain);
  if (hr < vr) return -committed(hero);
  return 0;
}

std::optional<HandState> parse_action_string(std::string_view s, GameConfig cfg,
                                             std::string* err) {
  HandState st(cfg);
  int slashes = 0;
  auto fail = [&](std::string msg) -> std::optional<HandState> {
    if (err) *err = std::move(msg);
    return std::nullopt;
  };
  size_t i = 0;
  while (i < s.size()) {
    if (s[i] == '/') {
      const bool runout_slash = st.needs_runout() && slashes < 3;
      const bool street_slash = !st.is_terminal() && slashes < st.street() && !st.street_has_actions();
      if (!runout_slash && !street_slash) return fail("unexpected '/' at " + std::to_string(i));
      ++slashes;
      ++i;
      continue;
    }
    size_t j = i + 1;
    if (s[i] == 'b')
      while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
    auto action = Action::parse(s.substr(i, j - i));
    if (!action) return fail("bad token at " + std::to_string(i));
    std::string why;
    if (!st.apply(*action, &why)) return fail(why + " at " + std::to_string(i));
    i = j;
  }
  return st;
}

}  // namespace pk
