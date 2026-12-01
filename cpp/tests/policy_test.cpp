#include "cfr/policy.h"

#include <gtest/gtest.h>

#include <fstream>
#include <map>
#include <numeric>
#include <sstream>

#include "abstraction/card_abstraction.h"
#include "cfr/checkpoint.h"
#include "cfr/dealer.h"
#include "fake_abstraction.h"

using namespace pk;
namespace fs = std::filesystem;

namespace {
constexpr int kBoardLen[4] = {0, 3, 4, 5};

std::string read_file(const fs::path& p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// Trains a tiny blueprint once per process on a fake 2-bucket abstraction.
struct Fixture {
  fs::path abs_dir, bp_dir;
  Fixture() {
    abs_dir = test_support::fake_abstraction("pk_fake_abs_2222", {169, 2, 2, 2});
    bp_dir = fs::temp_directory_path() / "pk_policy_blueprint";
    fs::create_directories(bp_dir);
    CardAbstraction ca = CardAbstraction::load(abs_dir);
    HunlDealer dealer = HunlDealer::from_abstraction(ca);
    BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
    MccfrConfig cfg;
    cfg.discount_every = 1000;
    cfg.discount_until = 5000;
    MccfrTrainer tr(tree, dealer, cfg);
    tr.run(5000);
    save_checkpoint(bp_dir / "checkpoint.bin", tr, tree, read_file(abs_dir / "meta.json"));
  }
};
const Fixture& fixture() {
  static const Fixture f;
  return f;
}
const BlueprintPolicy& policy() {
  static const BlueprintPolicy p =
      BlueprintPolicy::load(fixture().bp_dir, fixture().abs_dir, BettingAbstraction::preset("tiny"));
  return p;
}

Action random_real_action(const HandState& st, std::mt19937_64& rng) {
  const LegalActions la = st.legal();
  std::vector<Action> opts;
  if (la.fold) opts.push_back({Action::Fold});
  if (la.check) opts.push_back({Action::Check});
  if (la.call) opts.push_back({Action::Call});
  if (la.bet) {
    opts.push_back({Action::Bet, std::uniform_int_distribution<int>(la.min_to, la.max_to)(rng)});
    opts.push_back({Action::Bet, la.max_to});
  }
  return opts[std::uniform_int_distribution<size_t>(0, opts.size() - 1)(rng)];
}
}  // namespace

TEST(Policy, PseudoHarmonicTranslation) {
  EXPECT_DOUBLE_EQ(translate_low_prob(0.33, 0.75, 0.33), 1.0);
  EXPECT_DOUBLE_EQ(translate_low_prob(0.33, 0.75, 0.75), 0.0);
  const double A = 0.33, B = 0.75, x = 0.5;
  EXPECT_DOUBLE_EQ(translate_low_prob(A, B, x), ((B - x) * (1 + A)) / ((B - A) * (1 + x)));
  double prev = 1.1;
  for (double xx = 0.33; xx <= 0.75; xx += 0.01) {
    const double p = translate_low_prob(A, B, xx);
    EXPECT_LT(p, prev);
    prev = p;
  }
}

TEST(Policy, OnTreeHistoriesLocateExactly) {
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  std::mt19937_64 rng(4);
  for (int t = 0; t < 2000; ++t) {
    uint32_t n = tree.root();
    HandState real;
    while (tree.node(n).player != -1 && std::uniform_int_distribution<int>(0, 5)(rng) > 0) {
      const int i = std::uniform_int_distribution<int>(0, tree.node(n).num_actions - 1)(rng);
      ASSERT_TRUE(real.apply(tree.action(n, i)));
      n = tree.child(n, i);
    }
    ASSERT_EQ(policy().locate(real), n) << real.action_string();
  }
}

TEST(Policy, ActIsAlwaysLegalForArbitraryHistories) {
  std::mt19937_64 rng(5);
  int checked = 0, fallbacks = 0;
  for (int t = 0; t < 2000; ++t) {
    Card c[9];
    HunlDealer::deal_cards(rng, c);
    HandState real;
    while (!real.is_terminal()) {
      const int seat = static_cast<int>(real.to_act());
      const Card* hole = c + 2 * seat;
      const Card* board = kBoardLen[real.street()] ? c + 4 : nullptr;
      auto probs = policy().action_probs(real, hole, board);
      double sum = 0;
      for (auto& [a, p] : probs) {
        HandState copy = real;
        ASSERT_TRUE(copy.apply(a)) << real.action_string() << " + " << a.str();
        sum += p;
      }
      ASSERT_NEAR(sum, 1.0, 1e-5);
      if (policy().node(policy().locate(real)).player == -1) ++fallbacks;
      const Action mine = policy().act(real, hole, board, rng);
      ASSERT_TRUE(HandState(real).apply(mine)) << real.action_string() << " + " << mine.str();
      ++checked;
      real.apply(std::uniform_int_distribution<int>(0, 1)(rng) ? mine : random_real_action(real, rng));
    }
  }
  std::cout << "policy decisions checked " << checked << ", terminal-node fallbacks " << fallbacks << "\n";
  EXPECT_GT(checked, 2000);
}

TEST(Policy, TranslationIsStableWithinAHand) {
  std::mt19937_64 rng(11);
  for (int t = 0; t < 1000; ++t) {
    HandState real;
    uint32_t prev = policy().locate(real);
    while (!real.is_terminal()) {
      real.apply(random_real_action(real, rng));
      const uint32_t n = policy().locate(real);
      ASSERT_EQ(policy().locate(real), n);  // same history, same node
      const Node& p = policy().node(prev);
      if (p.player != -1) {
        ASSERT_GE(n, p.first_child) << real.action_string();
        ASSERT_LT(n, p.first_child + p.num_actions) << real.action_string();
      }
      prev = n;
    }
  }
}

TEST(Policy, OverCapRaiseMapsToAllInNotCall) {
  // tiny cap is 2: after b300b900 the SB re-raise to 3000 is over the cap.
  HandState real = *parse_action_string("b300b900b3000");
  const Node& n = policy().node(policy().locate(real));
  ASSERT_EQ(n.player, 0);
  EXPECT_EQ(n.street, 0);
  bool has_fold = false;
  for (const auto& [a, p] : policy().action_probs(real, parse_cards("7c2d").data(), nullptr))
    has_fold |= a.kind == Action::Fold;
  EXPECT_TRUE(has_fold);
}

TEST(Policy, ReleasesRegretsAfterLoading) {
  CardAbstraction ca = CardAbstraction::load(fixture().abs_dir);
  HunlDealer dealer = HunlDealer::from_abstraction(ca);
  BettingTree tree = BettingTree::build(BettingAbstraction::preset("tiny"));
  MccfrTrainer full(tree, dealer, MccfrConfig{});
  EXPECT_EQ(policy().strategy_bytes(),
            full.memory_bytes() - full.hi_count() * sizeof(int64_t) - full.lo_count() * sizeof(int32_t));
}

TEST(Policy, RangeProbsMatchActionProbsForEveryCombo) {
  std::mt19937_64 rng(21);
  int compared = 0;
  for (int t = 0; t < 60; ++t) {
    Card c[9];
    HunlDealer::deal_cards(rng, c);
    HandState real;
    while (!real.is_terminal()) {
      const Card* board = kBoardLen[real.street()] ? c + 4 : nullptr;
      CardMask used = 0;
      for (int i = 0; i < kBoardLen[real.street()]; ++i) used |= card_bit(c[4 + i]);
      // Every action any combo might take here, with its per-combo probability.
      std::map<std::string, std::vector<float>> by_action;
      for (int k = 0; k < kNumCombos; k += 7) {
        const Combo& h = combos()[k];
        if (used & (card_bit(h.c[0]) | card_bit(h.c[1]))) continue;
        for (const auto& [a, p] : policy().action_probs(real, h.c, board)) {
          auto& v = by_action[a.str()];
          if (v.empty()) v = policy().range_probs(real, board, a);
          ASSERT_NEAR(v[k], p, 1e-6) << real.action_string() << " " << a.str();
          ++compared;
        }
      }
      for (int k = 0; k < kNumCombos; ++k) {  // blocked combos are zero; the rest sum to 1
        const Combo& h = combos()[k];
        double sum = 0;
        for (auto& [_, v] : by_action) sum += v[k];
        if (used & (card_bit(h.c[0]) | card_bit(h.c[1]))) {
          ASSERT_EQ(sum, 0.0);
        } else if (k % 7 == 0) {
          ASSERT_NEAR(sum, 1.0, 1e-5);
        }
      }
      real.apply(std::uniform_int_distribution<int>(0, 1)(rng)
                     ? policy().act(real, c + 2 * static_cast<int>(real.to_act()), board, rng)
                     : random_real_action(real, rng));
    }
  }
  EXPECT_GT(compared, 10000);
}

TEST(Policy, PurificationZerosSubThresholdAndMatchesRangeProbs) {
  BlueprintPolicy bp =
      BlueprintPolicy::load(fixture().bp_dir, fixture().abs_dir, BettingAbstraction::preset("tiny"));
  EXPECT_FLOAT_EQ(bp.purify_threshold(), 0.01f);
  bp.set_purify_threshold(0.40f);
  HandState st;
  const auto hole = parse_cards("AsAh");
  const auto probs = bp.action_probs(st, hole.data(), nullptr);
  double sum = 0.0;
  bool saw_zero = false;
  for (const auto& [a, p] : probs) {
    if (p == 0.0f) saw_zero = true;
    else EXPECT_GE(p, 0.40f);
    sum += p;
    const auto rp = bp.range_probs(st, nullptr, a);
    // Find AsAh combo index
    for (int k = 0; k < kNumCombos; ++k) {
      const Combo& c = combos()[k];
      if ((c.c[0] == hole[0] && c.c[1] == hole[1]) || (c.c[0] == hole[1] && c.c[1] == hole[0])) {
        EXPECT_NEAR(rp[k], p, 1e-6);
      }
    }
  }
  EXPECT_NEAR(sum, 1.0, 1e-5);
  EXPECT_TRUE(saw_zero);

  // If threshold exceeds every action probability, nothing is zeroed out.
  bp.set_purify_threshold(0.99f);
  const auto unzeroed = bp.action_probs(st, hole.data(), nullptr);
  double u_sum = 0.0;
  for (const auto& [_, p] : unzeroed) u_sum += p;
  EXPECT_NEAR(u_sum, 1.0, 1e-5);
}

TEST(Policy, TranslatedRangeProbsBlendsOffTreeBets) {
  // Root in tiny preset offers check/call (c) and 1x pot bet (b300) and all-in (b20000).
  // An off-tree bet like b500 sits strictly between b300 and b20000.
  const HandState st;
  const Action off_tree{Action::Bet, 500};
  const auto exact = policy().range_probs(st, nullptr, off_tree);
  const auto blended = policy().translated_range_probs(st, nullptr, off_tree);
  double exact_sum = 0.0, blended_sum = 0.0;
  for (float x : exact) exact_sum += x;
  for (float x : blended) blended_sum += x;
  EXPECT_EQ(exact_sum, 0.0);
  EXPECT_GT(blended_sum, 0.0);
}

TEST(Policy, InspectAndRolloutActionEvs) {
  HandState st;
  ASSERT_TRUE(st.apply({Action::Bet, 500}));  // off-tree bet between 300 and all-in
  const auto hole = parse_cards("AsKs");
  const auto info = policy().inspect(st, hole.data(), nullptr);
  EXPECT_TRUE(info.translation.triggered);
  EXPECT_EQ(info.translation.real_token, "b500");
  EXPECT_FALSE(info.probs.empty());

  const std::vector<float> uniform(kNumCombos, 1.0f);
  const auto evs = policy().rollout_action_evs(st, hole.data(), nullptr, uniform, 80, 42);
  EXPECT_EQ(evs.size(), info.probs.size());
  bool saw_fold = false;
  for (const auto& r : evs) {
    if (r.action.kind == Action::Fold) {
      saw_fold = true;
      EXPECT_DOUBLE_EQ(r.ev_bb, 0.0);
    }
    EXPECT_GE(r.win_pct, 0.0);
    EXPECT_LE(r.win_pct, 100.0);
  }
  EXPECT_TRUE(saw_fold);
}
