#include "cfr/flop_solver.h"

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

int action_index(const FlopSolution& s, int node, Action::Kind kind) {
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
    const fs::path abs_dir = test_support::fake_abstraction("pk_fake_abs_flop", {169, 2, 2, 2});
    const fs::path bp_dir = fs::temp_directory_path() / "pk_flop_blueprint";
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

TEST(FlopSolver, PolarizedFlopSpotProducesValidStrategy) {
  const BlueprintPolicy& bp = make_test_blueprint();
  GameConfig cfg;
  cfg.stack = 300;
  const HandState root = *parse_action_string("ck/", cfg);
  ASSERT_EQ(root.street(), 1);
  const auto board = parse_cards("KhKd7c");
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 0.0f);
  const int nuts = combo_index("KsKc"), air = combo_index("3c5d"), catcher = combo_index("QhJd");
  r[0][nuts] = r[0][air] = 1.0f;
  r[1][catcher] = 1.0f;

  FlopSolverConfig fc;
  fc.first_bet = {0.75};
  fc.raise = {};
  fc.max_raises = 1;
  fc.iterations = 60;
  fc.turn_samples = 24;
  fc.safe_resolving = false;
  const FlopSolution s = FlopSolution::solve(root, board.data(), r, {}, bp, fc);
  const int bet = action_index(s, 0, Action::Bet);
  ASSERT_GE(bet, 0);
  double sum = 0.0;
  double bet_sum = 0.0;
  for (size_t a = 0; a < s.actions(0).size(); ++a) {
    const float p = s.prob(0, static_cast<int>(a), nuts);
    ASSERT_FALSE(std::isnan(p));
    ASSERT_GE(p, 0.0f);
    sum += p;
    if (s.actions(0)[a].kind == Action::Bet) bet_sum += p;
  }
  EXPECT_NEAR(sum, 1.0, 1e-4);
  EXPECT_GT(bet_sum, 0.5);
}

TEST(FlopSolver, SafeResolvingGadgetAndSearchPolicyFlopWork) {
  const BlueprintPolicy& bp = make_test_blueprint();
  const HandState root = *parse_action_string("ck/");
  const auto board = parse_cards("Ah9d6c");
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 1.0f);
  CardMask used3 = 0;
  for (Card c : board) used3 |= card_bit(c);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& cb = combos()[k];
    if (used3 & (card_bit(cb.c[0]) | card_bit(cb.c[1]))) r[0][k] = r[1][k] = 0.0f;
  }

  const std::vector<float> cfv = FlopSolution::blueprint_cfv(root, board.data(), r, bp, 0);
  EXPECT_EQ(cfv.size(), static_cast<size_t>(kNumCombos));
  bool any_nonzero = false;
  for (float v : cfv) {
    ASSERT_FALSE(std::isnan(v));
    any_nonzero |= (v != 0.0f);
  }
  EXPECT_TRUE(any_nonzero);

  RiverSolverConfig rc;
  rc.iterations = 30;
  rc.safe_resolving = true;
  TurnSolverConfig tc = default_turn_cfg(rc);
  tc.iterations = 20;
  FlopSolverConfig fc = default_flop_cfg(rc);
  fc.iterations = 20;
  const SearchPolicy sp(bp, rc, tc, fc);
  const auto hole = parse_cards("KsQs");
  const auto probs = sp.action_probs(root, hole.data(), board.data());
  double tot = 0.0;
  for (const auto& [a, p] : probs) {
    ASSERT_FALSE(std::isnan(p));
    ASSERT_GE(p, 0.0f);
    const auto rp = sp.range_probs(root, board.data(), a);
    EXPECT_NEAR(rp[combo_index("KsQs")], p, 1e-5);
    tot += p;
  }
  EXPECT_NEAR(tot, 1.0, 1e-4);
}
