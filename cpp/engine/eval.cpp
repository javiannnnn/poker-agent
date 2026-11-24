#include "engine/eval.h"

#include <array>
#include <bit>

namespace pk {
namespace {

using RankMask = uint32_t;  // bit r = rank r present

constexpr HandRank make_rank(Category cat, int k1 = 0, int k2 = 0, int k3 = 0, int k4 = 0, int k5 = 0) {
  return static_cast<HandRank>(cat) << 20 | k1 << 16 | k2 << 12 | k3 << 8 | k4 << 4 | k5;
}

inline int highest(uint32_t m) { return 31 - std::countl_zero(m); }

int straight_high_init(RankMask m) {
  RankMask with_low_ace = (m << 1) | ((m >> 12) & 1);  // bit 0 = ace-low
  for (int top = 13; top >= 4; --top)
    if (((with_low_ace >> (top - 4)) & 0x1F) == 0x1F) return top - 1;
  return -1;
}

void top_ranks_init(RankMask m, int n, int k[5]) {
  for (int i = 0; i < n; ++i) {
    if (!m) {
      k[i] = 0;
      continue;
    }
    k[i] = highest(m);
    m &= ~(RankMask{1} << k[i]);
  }
}

struct EvalTables {
  std::array<HandRank, 8192> straight_or_high{};
  std::array<HandRank, 8192> flush_rank{};
  std::array<uint16_t, 8192> top2{};
  std::array<uint16_t, 8192> top3{};

  EvalTables() {
    for (uint32_t m = 0; m < 8192; ++m) {
      const int st = straight_high_init(m);
      int k[5] = {};
      top_ranks_init(m, 5, k);
      if (st >= 0) {
        straight_or_high[m] = make_rank(Straight, st);
        flush_rank[m] = make_rank(StraightFlush, st);
      } else {
        straight_or_high[m] = make_rank(HighCard, k[0], k[1], k[2], k[3], k[4]);
        flush_rank[m] = make_rank(Flush, k[0], k[1], k[2], k[3], k[4]);
      }
      top2[m] = static_cast<uint16_t>((k[0] << 4) | k[1]);
      top3[m] = static_cast<uint16_t>((k[0] << 8) | (k[1] << 4) | k[2]);
    }
  }
};

const EvalTables& tables() {
  static const EvalTables t;
  return t;
}

inline void add_card(Card c, uint16_t suit_mask[4], uint16_t& m1, uint16_t& m2, uint16_t& m3, uint16_t& m4) {
  const uint16_t b = static_cast<uint16_t>(1u << rank(c));
  suit_mask[suit(c)] |= b;
  m4 |= m3 & b;
  m3 |= m2 & b;
  m2 |= m1 & b;
  m1 |= b;
}

inline HandRank eval_state(const uint16_t suit_mask[4], uint16_t m1, uint16_t m2, uint16_t m3, uint16_t m4) {
  const EvalTables& t = tables();
  // In any 5- or 7-card hand, if a suit has >= 5 cards, Quads and FullHouse are impossible
  // (at most 2 cards remain outside the flush suit, whereas Quads/FH require >= 3).
  uint16_t flush = 0;
  if (std::popcount(suit_mask[0]) >= 5) flush = suit_mask[0];
  else if (std::popcount(suit_mask[1]) >= 5) flush = suit_mask[1];
  else if (std::popcount(suit_mask[2]) >= 5) flush = suit_mask[2];
  else if (std::popcount(suit_mask[3]) >= 5) flush = suit_mask[3];
  if (flush) return t.flush_rank[flush];

  if (m4) {
    const int q = highest(m4);
    return make_rank(Quads, q, highest(m1 ^ (1u << q)));
  }
  if (m3) {
    const int tr = highest(m3);
    const uint16_t rest = static_cast<uint16_t>(m2 ^ (1u << tr));
    if (rest) return make_rank(FullHouse, tr, highest(rest));
  }
  const HandRank sh = t.straight_or_high[m1];
  if (sh >= (static_cast<HandRank>(Straight) << 20)) return sh;
  if (m3) {
    const int tr = highest(m3);
    return (static_cast<HandRank>(Trips) << 20) | (static_cast<HandRank>(tr) << 16) |
           (static_cast<HandRank>(t.top2[m1 ^ (1u << tr)]) << 8);
  }
  if (m2) {
    const int p1 = highest(m2);
    const uint16_t m2_rest = static_cast<uint16_t>(m2 ^ (1u << p1));
    if (m2_rest) {
      const int p2 = highest(m2_rest);
      return make_rank(TwoPair, p1, p2, highest(m1 ^ (1u << p1) ^ (1u << p2)));
    }
    return (static_cast<HandRank>(Pair) << 20) | (static_cast<HandRank>(p1) << 16) |
           (static_cast<HandRank>(t.top3[m1 ^ (1u << p1)]) << 4);
  }
  return sh;
}

}  // namespace

BoardEvalState BoardEvalState::from_board(const Card board[5]) {
  BoardEvalState s;
  for (int i = 0; i < 5; ++i) add_card(board[i], s.suit_mask, s.m1, s.m2, s.m3, s.m4);
  return s;
}

HandRank BoardEvalState::eval_with(Card c0, Card c1) const {
  uint16_t sm[4] = {suit_mask[0], suit_mask[1], suit_mask[2], suit_mask[3]};
  uint16_t l1 = m1, l2 = m2, l3 = m3, l4 = m4;
  add_card(c0, sm, l1, l2, l3, l4);
  add_card(c1, sm, l1, l2, l3, l4);
  return eval_state(sm, l1, l2, l3, l4);
}

HandRank eval5(const Card c[5]) {
  uint16_t sm[4] = {};
  uint16_t m1 = 0, m2 = 0, m3 = 0, m4 = 0;
  for (int i = 0; i < 5; ++i) add_card(c[i], sm, m1, m2, m3, m4);
  return eval_state(sm, m1, m2, m3, m4);
}

HandRank eval7(const Card c[7]) {
  uint16_t sm[4] = {};
  uint16_t m1 = 0, m2 = 0, m3 = 0, m4 = 0;
  for (int i = 0; i < 7; ++i) add_card(c[i], sm, m1, m2, m3, m4);
  return eval_state(sm, m1, m2, m3, m4);
}

}  // namespace pk
