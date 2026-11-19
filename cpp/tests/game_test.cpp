#include "engine/game.h"

#include <gtest/gtest.h>

#include "engine/cards.h"

using namespace pk;

namespace {
HandState parsed(std::string_view s) {
  std::string err;
  auto st = parse_action_string(s, {}, &err);
  EXPECT_TRUE(st.has_value()) << s << ": " << err;
  return st.value_or(HandState{});
}
bool parses(std::string_view s) { return parse_action_string(s).has_value(); }
}  // namespace

TEST(Game, FreshStateSmallBlindToActWithCorrectLegalActions) {
  HandState st;
  EXPECT_EQ(st.to_act(), Seat::SmallBlind);
  EXPECT_EQ(st.street(), 0);
  LegalActions la = st.legal();
  EXPECT_TRUE(la.fold);
  EXPECT_FALSE(la.check);
  EXPECT_TRUE(la.call);
  EXPECT_EQ(la.call_amount, 50);
  EXPECT_TRUE(la.bet);
  EXPECT_EQ(la.min_to, 200);
  EXPECT_EQ(la.max_to, 20000);
}

TEST(Game, OpenRaiseSizesValidated) {
  EXPECT_TRUE(parses("b200"));
  std::string err;
  EXPECT_FALSE(parse_action_string("b150", {}, &err).has_value());
  EXPECT_FALSE(err.empty());
  EXPECT_FALSE(parses("b20001"));
}

TEST(Game, IllegalActionLeavesStateUnchanged) {
  HandState st;
  std::string err;
  EXPECT_FALSE(st.apply({Action::Check}, &err));
  EXPECT_FALSE(err.empty());
  EXPECT_EQ(st.action_string(), "");
  EXPECT_EQ(st.to_act(), Seat::SmallBlind);
}

TEST(Game, LimpedPotCheckedDownIsShowdown) {
  HandState st = parsed("cb300c/kk/kk/kk");
  EXPECT_TRUE(st.is_terminal());
  EXPECT_FALSE(st.ended_by_fold());
  EXPECT_FALSE(st.needs_runout());
  EXPECT_EQ(st.pot(), 600);
}

TEST(Game, BigBlindHasOptionThenActsFirstPostflop) {
  HandState st = parsed("c");
  EXPECT_EQ(st.street(), 0);
  EXPECT_EQ(st.to_act(), Seat::BigBlind);
  st = parsed("ck");
  EXPECT_EQ(st.street(), 1);
  EXPECT_EQ(st.to_act(), Seat::BigBlind);
  EXPECT_EQ(st.street_committed(Seat::BigBlind), 0);
  EXPECT_EQ(st.committed(Seat::SmallBlind), 100);
}

TEST(Game, MinRaiseAfterPostflopBet) {
  HandState st = parsed("b200c/b300");
  EXPECT_EQ(st.to_act(), Seat::SmallBlind);
  EXPECT_EQ(st.legal().min_to, 600);
  EXPECT_EQ(st.legal().call_amount, 300);
}

TEST(Game, PreflopAllInCallNeedsRunout) {
  HandState st = parsed("b20000c");
  EXPECT_TRUE(st.is_terminal());
  EXPECT_TRUE(st.needs_runout());
  EXPECT_EQ(st.pot(), 40000);
  EXPECT_EQ(parsed("b20000c///").action_string(), st.action_string());
  EXPECT_FALSE(parses("b20000c////"));
}

TEST(Game, StackBlockedRaiseOffersOnlyAllIn) {
  HandState st = parsed("b200b600b1800b5400b16200");
  EXPECT_EQ(st.to_act(), Seat::BigBlind);
  LegalActions la = st.legal();
  EXPECT_TRUE(la.bet);
  EXPECT_EQ(la.max_to, 20000);
  EXPECT_EQ(la.min_to, 20000);
  EXPECT_FALSE(st.apply({Action::Bet, 19999}));
  EXPECT_TRUE(st.apply({Action::Bet, 20000}));
}

TEST(Game, NoBetOptionWhenFacingAllIn) {
  HandState st = parsed("b20000");
  LegalActions la = st.legal();
  EXPECT_FALSE(la.bet);
  EXPECT_TRUE(la.call);
  EXPECT_EQ(la.call_amount, 19900);
}

TEST(Game, FoldPreflopPaysBigBlind) {
  HandState st = parsed("f");
  EXPECT_TRUE(st.is_terminal());
  EXPECT_TRUE(st.ended_by_fold());
  EXPECT_EQ(st.net_chips(Seat::BigBlind, nullptr, nullptr, nullptr), 50);
  EXPECT_EQ(st.net_chips(Seat::SmallBlind, nullptr, nullptr, nullptr), -50);
}

TEST(Game, CannotFoldWhenNotFacingBet) { EXPECT_FALSE(parses("ckf")); }

TEST(Game, ShowdownNetChips) {
  HandState st = parsed("b300c/kk/kk/kk");
  auto board = parse_cards("2c7d9hJsQd");
  auto aces = parse_cards("AsAh");
  auto kings = parse_cards("KsKh");
  auto aces2 = parse_cards("AdAc");
  EXPECT_EQ(st.net_chips(Seat::BigBlind, aces.data(), kings.data(), board.data()), 300);
  EXPECT_EQ(st.net_chips(Seat::BigBlind, kings.data(), aces.data(), board.data()), -300);
  EXPECT_EQ(st.net_chips(Seat::BigBlind, aces.data(), aces2.data(), board.data()), 0);
}

TEST(Game, ActionStringRoundTrips) {
  for (std::string_view s : {"", "b200", "cb300c/kk/kk/kk", "c", "ck/", "b200c/b300",
                             "b20000c", "b200b600b1800b5400b16200", "f", "b200c/kb500c/"}) {
    EXPECT_EQ(parsed(s).action_string(), s);
  }
}

TEST(Game, ActionTokenParsing) {
  EXPECT_EQ(Action::parse("b600")->to, 600);
  EXPECT_EQ(Action::parse("k")->kind, Action::Check);
  EXPECT_FALSE(Action::parse("b").has_value());
  EXPECT_FALSE(Action::parse("x").has_value());
  EXPECT_EQ((Action{Action::Bet, 450}).str(), "b450");
}
