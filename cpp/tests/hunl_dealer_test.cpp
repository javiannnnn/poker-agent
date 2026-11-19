#include <gtest/gtest.h>

#include "abstraction/card_abstraction.h"
#include "abstraction/indexer.h"
#include "fake_abstraction.h"
#include "cfr/betting.h"
#include "cfr/dealer.h"
#include "cfr/mccfr.h"
#include "engine/eval.h"

using namespace pk;

namespace {
HunlDealer preflop_only_dealer(const HandIndexer& ix) {
  return HunlDealer([&ix](int street, const Card hole[2], const Card*) -> uint16_t {
    return street == 0 ? static_cast<uint16_t>(ix.index(0, hole, nullptr)) : 0;
  }, {169, 1, 1, 1});
}
}  // namespace

TEST(HunlDealer, DealsNineDistinctCards) {
  std::mt19937_64 rng(1);
  for (int t = 0; t < 100000; ++t) {
    Card c[9];
    HunlDealer::deal_cards(rng, c);
    CardMask m = 0;
    for (Card x : c) {
      ASSERT_LT(x, 52);
      ASSERT_FALSE(m & card_bit(x));
      m |= card_bit(x);
    }
  }
}

TEST(HunlDealer, BucketsAndShowdownMatchCards) {
  HandIndexer ix;
  HunlDealer d = preflop_only_dealer(ix);
  std::mt19937_64 a(7), b(7);
  for (int t = 0; t < 10000; ++t) {
    Card c[9];
    HunlDealer::deal_cards(a, c);
    const Deal deal = d.deal(b);
    Card h0[7] = {c[4], c[5], c[6], c[7], c[8], c[0], c[1]};
    Card h1[7] = {c[4], c[5], c[6], c[7], c[8], c[2], c[3]};
    const HandRank r0 = eval7(h0), r1 = eval7(h1);
    ASSERT_EQ(deal.showdown, r0 > r1 ? 1 : (r0 < r1 ? -1 : 0));
    ASSERT_EQ(deal.bucket[0][0], ix.index(0, c, nullptr));
    ASSERT_EQ(deal.bucket[1][0], ix.index(0, c + 2, nullptr));
    ASSERT_EQ(deal.bucket[0][3], 0);
  }
}

TEST(HunlDealer, ShowdownFrequenciesAreSymmetric) {
  HandIndexer ix;
  HunlDealer d = preflop_only_dealer(ix);
  std::mt19937_64 rng(3);
  int w0 = 0, w1 = 0, ties = 0;
  const int n = 100000;
  for (int t = 0; t < n; ++t) {
    const int s = d.deal(rng).showdown;
    (s > 0 ? w0 : s < 0 ? w1 : ties)++;
  }
  std::cout << "showdown: seat0 " << double(w0) / n << " seat1 " << double(w1) / n << " tie "
            << double(ties) / n << "\n";
  EXPECT_NEAR(double(w0) / n, double(w1) / n, 0.01);
  EXPECT_GT(double(ties) / n, 0.02);
  EXPECT_LT(double(ties) / n, 0.08);
}

TEST(HunlDealer, TinyTrainingIsFiniteAndLearnsPreflop) {
  HandIndexer ix;
  HunlDealer d = preflop_only_dealer(ix);
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  MccfrConfig cfg;
  cfg.threads = 2;
  cfg.discount_every = 10000;
  cfg.discount_until = 100000;
  MccfrTrainer tr(t, d, cfg);
  tr.run(200000);
  EXPECT_EQ(tr.iteration(), 200000u);
  EXPECT_EQ(tr.count_nonfinite(), 0u);
  auto aa = parse_cards("AsAh"), trash = parse_cards("7c2d");
  const auto s_aa = tr.average_strategy(t.root(), static_cast<uint16_t>(ix.index(0, aa.data(), nullptr)));
  const auto s_72 = tr.average_strategy(t.root(), static_cast<uint16_t>(ix.index(0, trash.data(), nullptr)));
  ASSERT_EQ(t.action(t.root(), 0).kind, Action::Fold);
  std::cout << "SB fold freq AA " << s_aa[0] << " 72o " << s_72[0] << "\n";
  EXPECT_GT(s_72[0], s_aa[0]);
}

TEST(HunlDealer, FromAbstractionUsesItsBuckets) {
  const auto dir = test_support::fake_abstraction("pk_fake_abs_2357", {169, 2, 3, 5});
  CardAbstraction ca = CardAbstraction::load(dir);
  HunlDealer d = HunlDealer::from_abstraction(ca);
  EXPECT_EQ(d.num_buckets(0), 169);
  EXPECT_EQ(d.num_buckets(3), 5);
  std::mt19937_64 a(9), b(9);
  for (int t = 0; t < 1000; ++t) {
    Card c[9];
    HunlDealer::deal_cards(a, c);
    const Deal deal = d.deal(b);
    ASSERT_EQ(deal.bucket[1][2], ca.bucket(2, c + 2, c + 4));
    ASSERT_EQ(deal.bucket[0][1], ca.bucket(1, c, c + 4));
  }
}
