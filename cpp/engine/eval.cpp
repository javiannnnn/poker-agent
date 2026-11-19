#include "engine/eval.h"

#include <bit>

namespace pk {
namespace {

using RankMask = uint32_t;  // bit r = rank r present

HandRank make_rank(Category cat, int k1 = 0, int k2 = 0, int k3 = 0, int k4 = 0, int k5 = 0) {
  return static_cast<HandRank>(cat) << 20 | k1 << 16 | k2 << 12 | k3 << 8 | k4 << 4 | k5;
}

int highest(RankMask m) { return 31 - std::countl_zero(m); }

// Rank of the straight's top card, or -1. Handles the A-2-3-4-5 wheel.
int straight_high(RankMask m) {
  RankMask with_low_ace = (m << 1) | ((m >> 12) & 1);  // bit 0 = ace-low
  for (int top = 13; top >= 4; --top)
    if (((with_low_ace >> (top - 4)) & 0x1F) == 0x1F) return top - 1;
  return -1;
}

// Top `n` ranks of `m`, packed into kickers k[0..n).
void top_ranks(RankMask m, int n, int k[5]) {
  for (int i = 0; i < n; ++i) {
    k[i] = highest(m);
    m &= ~(RankMask{1} << k[i]);
  }
}

HandRank eval_n(const Card* cards, int n) {
  RankMask suit_mask[kNumSuits] = {};
  int count[kNumRanks] = {};
  RankMask all = 0;
  for (int i = 0; i < n; ++i) {
    suit_mask[suit(cards[i])] |= RankMask{1} << rank(cards[i]);
    ++count[rank(cards[i])];
    all |= RankMask{1} << rank(cards[i]);
  }

  RankMask flush = 0;
  for (RankMask sm : suit_mask)
    if (std::popcount(sm) >= 5) flush = sm;
  if (flush) {
    int sf = straight_high(flush);
    if (sf >= 0) return make_rank(StraightFlush, sf);
  }

  RankMask quads = 0, trips = 0, pairs = 0;
  for (int r = 0; r < kNumRanks; ++r) {
    if (count[r] == 4) quads |= RankMask{1} << r;
    else if (count[r] == 3) trips |= RankMask{1} << r;
    else if (count[r] == 2) pairs |= RankMask{1} << r;
  }

  int k[5] = {};
  if (quads) {
    int q = highest(quads);
    return make_rank(Quads, q, highest(all & ~(RankMask{1} << q)));
  }
  if (trips) {
    int t = highest(trips);
    RankMask rest = (trips & ~(RankMask{1} << t)) | pairs;
    if (rest) return make_rank(FullHouse, t, highest(rest));
  }
  if (flush) {
    top_ranks(flush, 5, k);
    return make_rank(Flush, k[0], k[1], k[2], k[3], k[4]);
  }
  int st = straight_high(all);
  if (st >= 0) return make_rank(Straight, st);
  if (trips) {
    int t = highest(trips);
    top_ranks(all & ~(RankMask{1} << t), 2, k);
    return make_rank(Trips, t, k[0], k[1]);
  }
  if (std::popcount(pairs) >= 2) {
    int p1 = highest(pairs);
    int p2 = highest(pairs & ~(RankMask{1} << p1));
    int kicker = highest(all & ~(RankMask{1} << p1) & ~(RankMask{1} << p2));
    return make_rank(TwoPair, p1, p2, kicker);
  }
  if (pairs) {
    int p = highest(pairs);
    top_ranks(all & ~(RankMask{1} << p), 3, k);
    return make_rank(Pair, p, k[0], k[1], k[2]);
  }
  top_ranks(all, 5, k);
  return make_rank(HighCard, k[0], k[1], k[2], k[3], k[4]);
}

}  // namespace

HandRank eval5(const Card c[5]) { return eval_n(c, 5); }
HandRank eval7(const Card c[7]) { return eval_n(c, 7); }

}  // namespace pk
