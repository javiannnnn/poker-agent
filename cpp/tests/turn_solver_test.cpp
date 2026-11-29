#include "cfr/turn_solver.h"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "cfr/checkpoint.h"
#include "cfr/dealer.h"
#include "cfr/mccfr.h"
#include "cfr/search_policy.h"
#include "fake_abstraction.h"

using namespace pk;
namespace fs = std::filesystem;

namespace {

int combo_index(const std::string& cards) {
  const auto c = parse_cards(cards);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& x = combos()[k];
    if ((x.c[0] == c[0] && x.c[1] == c[1]) || (x.c[0] == c[1] && x.c[1] == c[0])) return k;
  }
  return -1;
}

int action_index(const TurnSolution& s, int node, Action::Kind kind) {
  for (size_t i = 0; i < s.actions(node).size(); ++i)
    if (s.actions(node)[i].kind == kind) return static_cast<int>(i);
  return -1;
}

std::string read_file(const fs::path& p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

const BlueprintPolicy& make_test_blueprint() {
  static const BlueprintPolicy p = [] {
    const fs::path abs_dir = test_support::fake_abstraction("pk_fake_abs_turn", {169, 2, 2, 2});
    const fs::path bp_dir = fs::temp_directory_path() / "pk_turn_blueprint";
    fs::create_directories(bp_dir);
    const CardAbstraction ca = CardAbstraction::load(abs_dir);
    const HunlDealer dealer = HunlDealer::from_abstraction(ca);
    const BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
    MccfrTrainer trainer(tree, dealer, MccfrConfig{});
    trainer.run(2000);
    save_checkpoint(bp_dir / "checkpoint.bin", trainer, tree, read_file(abs_dir / "meta.json"));
    return BlueprintPolicy::load(bp_dir, abs_dir, BettingAbstraction::preset("tiny"));
  }();
  return p;
}

}  // namespace

TEST(TurnSolver, PolarizedTurnSpotValueBetsNutsAndFoldsAirFacingBet) {
  const BlueprintPolicy& bp = make_test_blueprint();
  GameConfig cfg;
  cfg.stack = 300;  // 100 each in preflop, 200 behind = pot
  const HandState root = *parse_action_string("ck/kk/", cfg);
  ASSERT_EQ(root.street(), 2);
  const auto board = parse_cards("KhKd7c4s");
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 0.0f);
  const int nuts = combo_index("KsKc"), air = combo_index("3c5d"), catcher = combo_index("QhJd");
  r[0][nuts] = r[0][air] = 1.0f;
  r[1][catcher] = 1.0f;

  TurnSolverConfig tc;
  tc.first_bet = {1.0};
  tc.raise = {};
  tc.max_raises = 1;
  tc.iterations = 200;
  tc.river_samples = 48;
  const TurnSolution s = TurnSolution::solve(root, board.data(), r, {}, bp, tc);
  const int bet = action_index(s, 0, Action::Bet);
  ASSERT_GE(bet, 0);
  EXPECT_GT(s.prob(0, bet, nuts), 0.7f);
  const int facing = s.find({s.actions(0)[bet]});
  ASSERT_GE(facing, 0);
  const int call = action_index(s, facing, Action::Call);
  const int fold = action_index(s, facing, Action::Fold);
  ASSERT_GE(call, 0);
  ASSERT_GE(fold, 0);
  const double p_call = s.prob(facing, call, catcher);
  EXPECT_GT(p_call, 0.1);
  EXPECT_LT(p_call, 0.9);
}

TEST(TurnSolver, OffTreeTurnPathIsInsertedAndEmptyRangeFallsBack) {
  const BlueprintPolicy& bp = make_test_blueprint();
  const HandState root = *parse_action_string("ck/kk/");
  const auto board = parse_cards("Ah9d6c3s");
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 0.0f);
  r[0][combo_index("KsKc")] = 1.0f;
  r[1][combo_index("QhJd")] = 1.0f;

  TurnSolverConfig tc;
  tc.first_bet = {1.0};
  tc.iterations = 30;
  tc.river_samples = 4;
  const std::vector<Action> path = {{Action::Bet, 275}};  // off-tree size
  const TurnSolution s = TurnSolution::solve(root, board.data(), r, path, bp, tc);
  EXPECT_GE(s.find(path), 0);

  Range empty;
  for (auto& v : empty) v.assign(kNumCombos, 0.0f);
  const TurnSolution s_empty = TurnSolution::solve(root, board.data(), empty, {}, bp, tc);
  const int chk = action_index(s_empty, 0, Action::Check);
  ASSERT_GE(chk, 0);
  EXPECT_FLOAT_EQ(s_empty.prob(0, chk, 0), 1.0f);
}

TEST(SearchPolicy, TurnActionProbsAndRangeProbsAgree) {
  RiverSolverConfig rc;
  rc.iterations = 20;
  TurnSolverConfig tc;
  tc.iterations = 20;
  tc.river_samples = 4;
  const SearchPolicy sp(make_test_blueprint(), rc, tc);
  const auto board = parse_cards("Ah9d6c3s");
  const auto hole = parse_cards("KsQs");
  const HandState st = *parse_action_string("b300c/kk/");
  const auto probs = sp.action_probs(st, hole.data(), board.data());
  ASSERT_FALSE(probs.empty());
  double sum = 0.0;
  for (const auto& [a, p] : probs) {
    sum += p;
    const auto rp = sp.range_probs(st, board.data(), a);
    EXPECT_EQ(rp.size(), kNumCombos);
    EXPECT_NEAR(rp[combo_index("KsQs")], p, 1e-5);
  }
  EXPECT_NEAR(sum, 1.0, 1e-5);
}
