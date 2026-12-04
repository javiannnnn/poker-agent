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
#include "engine/eval.h"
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

TEST(TurnSolver, DefaultTurnConfigMatchesSearchPolicy) {
  RiverSolverConfig rc200;
  rc200.iterations = 200;
  const TurnSolverConfig tc200 = default_turn_cfg(rc200);
  EXPECT_EQ(tc200.first_bet, (std::vector<double>{0.5, 1.0}));
  EXPECT_EQ(tc200.raise, (std::vector<double>{1.0}));
  EXPECT_EQ(tc200.max_raises, rc200.max_raises);
  EXPECT_EQ(tc200.iterations, 150);
  EXPECT_EQ(tc200.river_samples, 8);
  EXPECT_TRUE(tc200.multi_continuation);
  EXPECT_TRUE(tc200.safe_resolving);

  RiverSolverConfig rc0;
  rc0.iterations = 0;
  EXPECT_EQ(default_turn_cfg(rc0).iterations, 0);
}

namespace pk {
class TurnSolverTestPeer {
 public:
  static TurnSolution setup_with_scratch(const HandState& root, const Card board[4],
                                           const Range& ranges, const std::vector<Action>& path,
                                           const BlueprintPolicy& bp, const TurnSolverConfig& cfg) {
    return TurnSolution::solve_impl(root, board, ranges, path, bp, cfg, nullptr, true);
  }
  static int num_nodes(const TurnSolution& s) { return static_cast<int>(s.nodes_.size()); }
  static bool is_river_leaf(const TurnSolution& s, int n) { return s.nodes_[n].is_river_leaf; }
  static int num_river_cards(const TurnSolution& s) {
    return static_cast<int>(s.river_cards_.size());
  }
  static Card river_card(const TurnSolution& s, int ri) { return s.river_cards_[ri].card; }
  static const std::vector<BlueprintRiverNode>& river_sub(const TurnSolution& s, int n) {
    return s.nodes_[n].river_sub;
  }
  static std::vector<float> eval_leaf_matrix(const TurnSolution& s, int n, int p, int ri,
                                             const std::vector<float>& opp_full) {
    std::vector<float> opp_compact(s.num_active_, 0.0f);
    for (int k = 0; k < kNumCombos; ++k) {
      const int idx = s.combo_to_active_[k];
      if (idx >= 0) opp_compact[idx] = opp_full[k];
    }
    std::vector<float> out_compact(s.num_active_, 0.0f);
    s.eval_river_leaf_matrix(n, p, ri, 1.0f, opp_compact.data(), out_compact.data());
    std::vector<float> out_full(kNumCombos, 0.0f);
    for (int k = 0; k < kNumCombos; ++k) {
      const int idx = s.combo_to_active_[k];
      if (idx >= 0) out_full[k] = out_compact[idx];
    }
    return out_full;
  }
};
}  // namespace pk

namespace {

std::vector<double> ref_eval_river_subtree(const std::vector<BlueprintRiverNode>& sub, int sn, int p,
                                           const Card board5[5], const BlueprintPolicy& bp,
                                           const std::vector<double>& opp_reach) {
  CardMask used = 0;
  for (int i = 0; i < 5; ++i) used |= card_bit(board5[i]);
  const BlueprintRiverNode& node = sub[sn];
  std::vector<double> out(kNumCombos, 0.0);
  if (node.player < 0) {
    const BoardEvalState bs = BoardEvalState::from_board(board5);
    std::vector<uint32_t> ranks(kNumCombos, 0);
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if (!(used & (card_bit(c.c[0]) | card_bit(c.c[1])))) ranks[k] = bs.eval_with(c.c[0], c.c[1]);
    }
    for (int h = 0; h < kNumCombos; ++h) {
      const Combo& ch = combos()[h];
      const CardMask hm = card_bit(ch.c[0]) | card_bit(ch.c[1]);
      if (used & hm) continue;
      double acc = 0.0;
      for (int o = 0; o < kNumCombos; ++o) {
        if (opp_reach[o] <= 0.0) continue;
        const Combo& co = combos()[o];
        const CardMask om = card_bit(co.c[0]) | card_bit(co.c[1]);
        if ((used & om) || (hm & om)) continue;
        if (node.folder >= 0) {
          const double pay = node.folder == p ? -node.contrib[p] : node.contrib[1 - p];
          acc += pay * opp_reach[o];
        } else {
          const double pay = node.contrib[p];
          if (ranks[h] > ranks[o]) acc += pay * opp_reach[o];
          else if (ranks[h] < ranks[o]) acc -= pay * opp_reach[o];
        }
      }
      out[h] = acc;
    }
    return out;
  }
  const int na = static_cast<int>(node.children.size());
  std::vector<std::vector<float>> probs(kNumCombos, std::vector<float>(na, 0.0f));
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    bp.average_strategy_into(node.bp_node, bp.river_bucket(c.c, board5), probs[k].data());
  }
  if (node.player == p) {
    for (int a = 0; a < na; ++a) {
      const auto cv = ref_eval_river_subtree(sub, node.children[a], p, board5, bp, opp_reach);
      for (int k = 0; k < kNumCombos; ++k) out[k] += probs[k][a] * cv[k];
    }
    return out;
  }
  for (int a = 0; a < na; ++a) {
    std::vector<double> next_r(kNumCombos, 0.0);
    for (int k = 0; k < kNumCombos; ++k) next_r[k] = opp_reach[k] * probs[k][a];
    const auto cv = ref_eval_river_subtree(sub, node.children[a], p, board5, bp, next_r);
    for (int k = 0; k < kNumCombos; ++k) out[k] += cv[k];
  }
  return out;
}

}  // namespace

TEST(TurnSolver, BucketMatrixMatchesDirectRiverSubtreeEval) {
  const BlueprintPolicy& bp = make_test_blueprint();
  const HandState root = *parse_action_string("b300c/kk/");
  const auto board = parse_cards("KhKd7c4s");
  CardMask used4 = 0;
  for (Card c : board) used4 |= card_bit(c);

  // Non-uniform asymmetric ranges that include ties (pocket pairs, same kickers) and blockers.
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 0.0f);
  std::mt19937_64 rng(123);
  double sum0 = 0.0, sum1 = 0.0;
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& c = combos()[k];
    if (used4 & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
    if (k % 5 == 0) continue;  // leave gaps to exercise sparse active combos
    r[0][k] = static_cast<float>(std::uniform_real_distribution<double>(0.05, 1.5)(rng));
    r[1][k] = static_cast<float>(std::uniform_real_distribution<double>(0.05, 1.5)(rng));
    sum0 += r[0][k];
    sum1 += r[1][k];
  }
  for (int k = 0; k < kNumCombos; ++k) {
    r[0][k] = static_cast<float>(r[0][k] / sum0);
    r[1][k] = static_cast<float>(r[1][k] / sum1);
  }

  TurnSolverConfig tc;
  tc.first_bet = {1.0};
  tc.raise = {};
  tc.max_raises = 1;
  tc.iterations = 0;
  tc.multi_continuation = false;
  const std::vector<Action> path = {{Action::Bet, 350}};  // off-tree turn bet
  const TurnSolution sol =
      TurnSolverTestPeer::setup_with_scratch(root, board.data(), r, path, bp, tc);

  // Pick a river leaf reached after the off-tree turn bet + call, and a check-check leaf.
  const int off_leaf = sol.find({{Action::Bet, 350}, {Action::Call}});
  const int chk_leaf = sol.find({{Action::Check}, {Action::Check}});
  ASSERT_GE(off_leaf, 0);
  ASSERT_GE(chk_leaf, 0);
  ASSERT_TRUE(TurnSolverTestPeer::is_river_leaf(sol, off_leaf));
  ASSERT_TRUE(TurnSolverTestPeer::is_river_leaf(sol, chk_leaf));

  for (int leaf : {chk_leaf, off_leaf}) {
    const auto& sub = TurnSolverTestPeer::river_sub(sol, leaf);
    for (int ri : {0, 11, 27}) {
      const Card rc = TurnSolverTestPeer::river_card(sol, ri);
      const Card board5[5] = {board[0], board[1], board[2], board[3], rc};
      const CardMask used5 = used4 | card_bit(rc);
      for (int p : {0, 1}) {
        std::vector<float> opp_f(kNumCombos, 0.0f);
        std::vector<double> opp_d(kNumCombos, 0.0);
        for (int k = 0; k < kNumCombos; ++k) {
          const Combo& c = combos()[k];
          if (!(used5 & (card_bit(c.c[0]) | card_bit(c.c[1])))) {
            opp_f[k] = r[1 - p][k];
            opp_d[k] = r[1 - p][k];
          }
        }
        const std::vector<float> got = TurnSolverTestPeer::eval_leaf_matrix(sol, leaf, p, ri, opp_f);
        const std::vector<double> want = ref_eval_river_subtree(sub, 0, p, board5, bp, opp_d);
        for (int k = 0; k < kNumCombos; ++k) {
          if (r[p][k] <= 0.0f && r[1 - p][k] <= 0.0f) continue;
          const Combo& c = combos()[k];
          if (used5 & (card_bit(c.c[0]) | card_bit(c.c[1]))) continue;
          ASSERT_NEAR(got[k], want[k], std::max(0.02, 1e-4 * std::abs(want[k])))
              << "leaf=" << leaf << " ri=" << ri << " p=" << p << " k=" << k;
        }
      }
    }
  }
}

TEST(TurnSolver, MultiContinuationProducesValidStrategy) {
  const BlueprintPolicy& bp = make_test_blueprint();
  GameConfig cfg;
  cfg.stack = 300;
  const HandState root = *parse_action_string("ck/kk/", cfg);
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
  tc.iterations = 100;
  tc.river_samples = 12;
  tc.multi_continuation = true;
  const TurnSolution s = TurnSolution::solve(root, board.data(), r, {}, bp, tc);
  const int bet = action_index(s, 0, Action::Bet);
  ASSERT_GE(bet, 0);
  double sum = 0.0;
  for (size_t a = 0; a < s.actions(0).size(); ++a) {
    const float p = s.prob(0, static_cast<int>(a), nuts);
    ASSERT_FALSE(std::isnan(p));
    sum += p;
  }
  EXPECT_NEAR(sum, 1.0, 1e-4);
  EXPECT_GT(s.prob(0, bet, nuts), 0.6f);
}

TEST(TurnSolver, SafeResolvingGadgetAndBlueprintCfvWork) {
  const BlueprintPolicy& bp = make_test_blueprint();
  const HandState root = *parse_action_string("ck/kk/");
  const auto board = parse_cards("Ah9d6c3s");
  Range r;
  for (auto& v : r) v.assign(kNumCombos, 1.0f);
  CardMask used4 = 0;
  for (Card c : board) used4 |= card_bit(c);
  for (int k = 0; k < kNumCombos; ++k) {
    const Combo& cb = combos()[k];
    if (used4 & (card_bit(cb.c[0]) | card_bit(cb.c[1]))) r[0][k] = r[1][k] = 0.0f;
  }

  const std::vector<float> cfv = TurnSolution::blueprint_cfv(root, board.data(), r, bp, 0);
  EXPECT_EQ(cfv.size(), static_cast<size_t>(kNumCombos));
  bool any_nonzero = false;
  for (float v : cfv) {
    ASSERT_FALSE(std::isnan(v));
    any_nonzero |= (v != 0.0f);
  }
  EXPECT_TRUE(any_nonzero);

  RiverSolverConfig rc;
  rc.iterations = 40;
  rc.safe_resolving = true;
  TurnSolverConfig tc;
  tc.iterations = 40;
  tc.river_samples = 4;
  tc.multi_continuation = true;
  tc.safe_resolving = true;
  const SearchPolicy sp(bp, rc, tc);
  const auto hole = parse_cards("KsQs");
  double tot = 0.0;
  for (const auto& [a, p] : sp.action_probs(root, hole.data(), board.data())) {
    (void)a;
    ASSERT_FALSE(std::isnan(p));
    ASSERT_GE(p, 0.0f);
    tot += p;
  }
  EXPECT_NEAR(tot, 1.0, 1e-4);
}
