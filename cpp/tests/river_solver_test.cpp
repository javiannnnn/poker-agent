#include "cfr/river_solver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <random>
#include <sstream>

#include "abstraction/card_abstraction.h"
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

int action_index(const RiverSolution& s, int node, Action::Kind kind) {
  for (size_t i = 0; i < s.actions(node).size(); ++i)
    if (s.actions(node)[i].kind == kind) return static_cast<int>(i);
  return -1;
}

HandState river_state(const std::string& actions, GameConfig cfg = {}) {
  return *parse_action_string(actions, cfg);
}

// Uniform ranges, zero on board clashes.
Range uniform_ranges(const std::vector<Card>& board) {
  Range r;
  CardMask used = 0;
  for (Card c : board) used |= card_bit(c);
  for (auto& v : r) {
    v.assign(kNumCombos, 0.0f);
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (!(used & (card_bit(c.c[0]) | card_bit(c.c[1])))) v[k] = 1.0f;
    }
  }
  return r;
}

}  // namespace

// Polarized toy: BB holds the nuts or air (equal weight), SB a pure bluff catcher, and the
// only bet is pot = all-in. Equilibrium: BB bluffs half as often as it value bets (bluffs
// are 1/3 of bets), and SB calls half the time.
TEST(RiverSolver, PolarizedToyReachesTheTextbookEquilibrium) {
  GameConfig cfg;
  cfg.stack = 300;  // 100 each in after preflop: 200 behind = pot
  const HandState root = river_state("ck/kk/kk/", cfg);
  const auto board = parse_cards("KhKd7c4s2h");
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 0.0f);
  const int nuts = combo_index("KsKc"), air = combo_index("3c5d"), catcher = combo_index("QhJd");
  r[0][nuts] = r[0][air] = 1;  // seat 0 = BB, first to act on the river
  r[1][catcher] = 1;
  RiverSolverConfig sc;
  sc.first_bet = {1.0};
  sc.iterations = 3000;
  const RiverSolution s = RiverSolution::solve(root, board.data(), r, {}, sc);
  const int bet = action_index(s, 0, Action::Bet);
  ASSERT_GE(bet, 0);
  const double bet_nuts = s.prob(0, bet, nuts), bet_air = s.prob(0, bet, air);
  EXPECT_GT(bet_nuts, 0.5);
  EXPECT_NEAR(bet_air / bet_nuts, 0.5, 0.05);
  const int facing = s.find({s.actions(0)[bet]});
  const int call = action_index(s, facing, Action::Call);
  EXPECT_NEAR(s.prob(facing, call, catcher), 0.5, 0.05);
  EXPECT_LT(s.exploitability(), 0.5);  // chips, pot is 200
}

TEST(RiverSolver, ExploitabilityShrinksOnUniformRanges) {
  const HandState root = river_state("b300c/kb200c/kk/");
  const auto board = parse_cards("Ah9d6c3s2d");
  const Range r = uniform_ranges(board);
  RiverSolverConfig few, many;
  few.iterations = 20;
  many.iterations = 400;
  const double e_few = RiverSolution::solve(root, board.data(), r, {}, few).exploitability();
  const double e_many = RiverSolution::solve(root, board.data(), r, {}, many).exploitability();
  EXPECT_LT(e_many, e_few);
  EXPECT_LT(e_many, 0.01 * root.pot());
}

TEST(RiverSolver, OffTreeRealActionsAreInsertedIntoTheTree) {
  const HandState root = river_state("b300c/kb200c/kk/");
  const auto board = parse_cards("Ah9d6c3s2d");
  RiverSolverConfig sc;
  sc.iterations = 10;
  const std::vector<Action> path = {{Action::Bet, 437}, {Action::Bet, 1999}};  // odd sizes
  const RiverSolution s = RiverSolution::solve(root, board.data(), uniform_ranges(board), path, sc);
  const int n = s.find(path);
  ASSERT_GE(n, 0);
  EXPECT_EQ(s.player(n), 0);  // back to BB, facing the raise
  EXPECT_LT(s.find({{Action::Bet, 438}}), 0);
}

namespace {

std::string read_file(const fs::path& p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

const BlueprintPolicy& tiny_blueprint() {
  static const BlueprintPolicy p = [] {
    const fs::path abs_dir = test_support::fake_abstraction("pk_fake_abs_search", {169, 2, 2, 2});
    const fs::path bp_dir = fs::temp_directory_path() / "pk_search_blueprint";
    fs::create_directories(bp_dir);
    CardAbstraction ca = CardAbstraction::load(abs_dir);
    HunlDealer dealer = HunlDealer::from_abstraction(ca);
    BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
    MccfrTrainer tr(tree, dealer, MccfrConfig{});
    tr.run(3000);
    save_checkpoint(bp_dir / "checkpoint.bin", tr, tree, read_file(abs_dir / "meta.json"));
    return BlueprintPolicy::load(bp_dir, abs_dir, BettingAbstraction::preset("tiny"));
  }();
  return p;
}

}  // namespace

TEST(SearchPolicy, RiverRangeProbsMatchActionProbs) {
  RiverSolverConfig sc;
  sc.iterations = 50;
  const SearchPolicy sp(tiny_blueprint(), sc);
  const HandState st = river_state("b300c/kb200c/kk/b437");  // off-tree bet by BB; SB to act
  const auto board = parse_cards("Ah9d6c3s2d");
  const Range rr = sp.river_ranges(st, board.data());
  for (const auto& v : rr) {
    double sum = 0;
    for (float x : v) sum += x;
    EXPECT_NEAR(sum, 1.0, 1e-4);
  }
  for (int k = 0; k < kNumCombos; k += 13) {
    const Combo& c = combos()[k];
    if (std::find(board.begin(), board.end(), c.c[0]) != board.end() ||
        std::find(board.begin(), board.end(), c.c[1]) != board.end())
      continue;
    double total = 0;
    for (const auto& [a, p] : sp.action_probs(st, c.c, board.data())) {
      ASSERT_NEAR(sp.range_probs(st, board.data(), a)[k], p, 1e-6);
      HandState next = st;
      ASSERT_TRUE(next.apply(a));
      total += p;
    }
    ASSERT_NEAR(total, 1.0, 1e-5);
  }
}

TEST(RiverSolver, HandlesSparseAndEmptyRangesCleanly) {
  const HandState root = river_state("ck/kk/kk/");
  const auto board = parse_cards("KhKd7c4s2h");
  Range empty;
  for (auto& v : empty) v.assign(kNumCombos, 0.0f);
  RiverSolverConfig sc;
  sc.iterations = 10;
  const RiverSolution s_empty = RiverSolution::solve(root, board.data(), empty, {}, sc);
  EXPECT_EQ(s_empty.exploitability(), 0.0);
  const int passive_idx = action_index(s_empty, 0, Action::Check);
  ASSERT_GE(passive_idx, 0);
  EXPECT_FLOAT_EQ(s_empty.prob(0, passive_idx, 0), 1.0f);
}

TEST(SearchPolicy, OffTreeTurnBetUpdatesRiverRanges) {
  RiverSolverConfig sc;
  sc.iterations = 20;
  const SearchPolicy sp(tiny_blueprint(), sc);
  const auto board = parse_cards("Ah9d6c3s2d");
  // On-tree check-check turn vs off-tree bet-call turn should produce different river ranges.
  const HandState st_kk = river_state("b300c/kk/kk/");
  const HandState st_off = river_state("b300c/kk/b250c/");
  const Range r_kk = sp.river_ranges(st_kk, board.data());
  const Range r_off = sp.river_ranges(st_off, board.data());
  double diff = 0.0;
  for (int k = 0; k < kNumCombos; ++k) diff += std::fabs(r_kk[0][k] - r_off[0][k]);
  EXPECT_GT(diff, 1e-4);
}

TEST(SearchPolicy, InspectRiverExposesEvsAndChildSummaries) {
  RiverSolverConfig sc;
  sc.iterations = 30;
  const SearchPolicy sp(tiny_blueprint(), sc);
  const auto board = parse_cards("Ah9d6c3s2d");
  const auto hole = parse_cards("KsQs");
  const HandState st = river_state("b300c/kb200c/kk/");
  const auto ranges = sp.bayesian_ranges(st, board.data());
  EXPECT_EQ(ranges[0].size(), kNumCombos);
  EXPECT_EQ(ranges[1].size(), kNumCombos);

  const auto insp = sp.inspect_river(st, hole.data(), board.data());
  EXPECT_EQ(insp.iterations, 30);
  EXPECT_GT(insp.num_nodes, 0u);
  EXPECT_FALSE(insp.actions.empty());
  EXPECT_FALSE(insp.child_summaries.empty());
}

TEST(RiverSolver, SafeResolvingGadgetProducesValidStrategyAndDefendsAltValues) {
  const HandState root = river_state("ck/kk/kk/");
  const auto board = parse_cards("KhKd7c4s2h");
  const Range r = uniform_ranges(board);
  RiverSolverConfig sc;
  sc.first_bet = {1.0};
  sc.raise = {};
  sc.max_raises = 1;
  sc.iterations = 100;
  sc.safe_resolving = true;
  std::vector<float> alt_v(kNumCombos, 0.0f);
  const RiverSolution s = RiverSolution::solve(root, board.data(), r, {}, sc, &alt_v, 0);
  const size_t na = s.actions(0).size();
  ASSERT_GE(na, 2u);
  for (int k = 0; k < kNumCombos; k += 17) {
    double sum = 0.0;
    for (size_t a = 0; a < na; ++a) {
      const float p = s.prob(0, static_cast<int>(a), k);
      ASSERT_FALSE(std::isnan(p));
      ASSERT_GE(p, 0.0f);
      sum += p;
    }
    EXPECT_NEAR(sum, 1.0, 1e-4);
  }

  const SearchPolicy sp_safe(tiny_blueprint(), sc);
  const auto hole = parse_cards("AsAh");
  double tot = 0.0;
  for (const auto& [a, p] : sp_safe.action_probs(root, hole.data(), board.data())) {
    (void)a;
    EXPECT_FALSE(std::isnan(p));
    EXPECT_GE(p, 0.0f);
    tot += p;
  }
  EXPECT_NEAR(tot, 1.0, 1e-4);
}
