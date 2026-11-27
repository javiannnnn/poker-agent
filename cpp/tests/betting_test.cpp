#include "cfr/betting.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>

#include "engine/game.h"

using namespace pk;

namespace {
std::vector<std::string> root_tokens(const BettingTree& t) {
  std::vector<std::string> out;
  for (int i = 0; i < t.node(t.root()).num_actions; ++i) out.push_back(t.action(t.root(), i).str());
  return out;
}

// Walks every node, checking it against the engine replayed along the same path.
void check_against_engine(const BettingTree& t) {
  std::function<void(uint32_t, HandState)> walk = [&](uint32_t n, HandState st) {
    const Node& node = t.node(n);
    ASSERT_EQ(parse_action_string(t.action_string(n))->action_string(), st.action_string());
    ASSERT_EQ(node.player == -1, st.is_terminal()) << st.action_string();
    if (node.player == -1) {
      ASSERT_EQ(node.fold_terminal, st.ended_by_fold());
      ASSERT_EQ(node.contrib[0], st.committed(Seat::BigBlind));
      ASSERT_EQ(node.contrib[1], st.committed(Seat::SmallBlind));
      return;
    }
    ASSERT_EQ(node.player, static_cast<int>(st.to_act()));
    ASSERT_EQ(node.street, st.street());
    for (int i = 0; i < node.num_actions; ++i) {
      HandState next = st;
      ASSERT_TRUE(next.apply(t.action(n, i))) << st.action_string() << " + " << t.action(n, i).str();
      walk(t.child(n, i), next);
    }
  };
  walk(t.root(), HandState{});
}
}  // namespace

TEST(Betting, UnknownPresetThrows) {
  EXPECT_THROW(BettingAbstraction::preset("nope"), std::invalid_argument);
}

TEST(Betting, TinyRootActions) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  EXPECT_EQ(t.node(t.root()).player, 1);
  EXPECT_EQ(root_tokens(t), (std::vector<std::string>{"f", "c", "b300", "b20000"}));
}

TEST(Betting, TinyTreeMatchesEngine) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  check_against_engine(t);
  RecordProperty("tiny_nodes", static_cast<int>(t.num_nodes()));
}

TEST(Betting, SmallTreeMatchesEngine) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("small"));
  check_against_engine(t);
  RecordProperty("small_nodes", static_cast<int>(t.num_nodes()));
  std::cout << "small tree nodes: " << t.num_nodes() << "\n";
}

TEST(Betting, NearAllInSizeBecomesAllIn) {
  HandState st = *parse_action_string("b5400c");  // flop, pot 10800, max_to 14600
  auto acts = abstract_actions(st, BettingAbstraction::preset("small"), 0);
  std::vector<std::string> toks;
  for (auto& a : acts) toks.push_back(a.str());
  EXPECT_EQ(toks, (std::vector<std::string>{"k", "b3564", "b8100", "b14600"}));
}

TEST(Betting, SmallRespectsRaiseCapsExceptAllIn) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("small"));
  const int cap[4] = {3, 2, 2, 2};
  std::function<void(uint32_t, HandState, int)> walk = [&](uint32_t n, HandState st, int bets) {
    const Node& node = t.node(n);
    if (node.player == -1) return;
    for (int i = 0; i < node.num_actions; ++i) {
      const Action& a = t.action(n, i);
      const bool allin = a.kind == Action::Bet && a.to == st.legal().max_to;
      if (a.kind == Action::Bet && !allin) {
        ASSERT_LT(bets, cap[node.street]) << t.action_string(t.child(n, i));
      }
      HandState next = st;
      next.apply(a);
      const int b = next.street() != st.street() ? 0 : bets + (a.kind == Action::Bet);
      walk(t.child(n, i), next, b);
    }
  };
  walk(t.root(), HandState{}, 0);
}

TEST(Betting, CappedStreetStillOffersAllIn) {
  // tiny: SB opens 300, BB raises to 900 -> cap 2 reached; SB may still shove.
  HandState st = *parse_action_string("b300b900");
  auto acts = abstract_actions(st, BettingAbstraction::preset("tiny"), 2);
  std::vector<std::string> toks;
  for (auto& a : acts) toks.push_back(a.str());
  EXPECT_EQ(toks, (std::vector<std::string>{"f", "c", "b20000"}));
}

TEST(Betting, FingerprintStableAndDistinct) {
  auto tiny = BettingAbstraction::preset("tiny"), small = BettingAbstraction::preset("small");
  EXPECT_EQ(BettingTree::build(tiny).fingerprint(), BettingTree::build(tiny).fingerprint());
  EXPECT_NE(BettingTree::build(tiny).fingerprint(), BettingTree::build(small).fingerprint());
}

TEST(Betting, FoldTerminalRecordsFolder) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  const uint32_t fold = t.child(t.root(), 0);  // SB folds preflop
  EXPECT_TRUE(t.node(fold).fold_terminal);
  EXPECT_EQ(t.node(fold).folder, 1);
}

TEST(Betting, MediumPresetShape) {
  const BettingTree t = BettingTree::build(BettingAbstraction::preset("medium"));
  EXPECT_EQ(t.num_nodes(), 466130u);
  uint64_t actions[4] = {0, 0, 0, 0};
  for (uint32_t n = 0; n < t.num_nodes(); ++n)
    if (t.node(n).player >= 0) actions[t.node(n).street] += t.node(n).num_actions;
  EXPECT_EQ(actions[0], 489u);
  EXPECT_EQ(actions[1], 7296u);
  EXPECT_EQ(actions[2], 65096u);
  EXPECT_EQ(actions[3], 393248u);
  check_against_engine(t);
}

TEST(Betting, LargeLeanPresetShape) {
  const BettingTree t = BettingTree::build(BettingAbstraction::preset("large_lean"));
  uint64_t actions[4] = {0, 0, 0, 0};
  for (uint32_t n = 0; n < t.num_nodes(); ++n)
    if (t.node(n).player >= 0) actions[t.node(n).street] += t.node(n).num_actions;
  EXPECT_EQ(actions[0], 1701u);
  EXPECT_EQ(actions[1], 25328u);
  EXPECT_EQ(actions[2], 178708u);
  EXPECT_EQ(actions[3], 549520u);
}
