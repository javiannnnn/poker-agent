#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <random>

#include "abstraction/card_abstraction.h"
#include "cfr/fast_rng.h"
#include "engine/cards.h"
#include "engine/eval.h"

namespace pk {

// One chance outcome as the trainer sees it: each seat's bucket per street and
// the showdown result (+1 seat 0 wins, -1 seat 1 wins, 0 tie).
struct Deal {
  std::array<std::array<uint16_t, 4>, 2> bucket;
  int8_t showdown;
};

// Lazy HUNL deal: defers street bucket lookups and showdown evaluation until
// actually needed by traverse() (avoids 246 MB river.u16 misses and eval7 on early folds/prunes).
struct LazyDeal {
  const CardAbstraction* ca = nullptr;
  Card cards[9]{};  // [0..1] seat 0, [2..3] seat 1, [4..8] board
  mutable uint16_t bucket[2][4]{};
  mutable int8_t showdown = 2;  // 2 = uncomputed

  inline void init(const CardAbstraction* abstraction, const Card c[9]) {
    ca = abstraction;
    std::memcpy(cards, c, 9);
    for (int p = 0; p < 2; ++p)
      for (int s = 0; s < 4; ++s) bucket[p][s] = UINT16_MAX;
    showdown = 2;
  }

  inline uint16_t get_bucket(int p, int s) const {
    uint16_t b = bucket[p][s];
    if (b == UINT16_MAX) {
      b = ca->bucket_unchecked(s, cards + 2 * p, s ? cards + 4 : nullptr);
      bucket[p][s] = b;
    }
    return b;
  }

  inline int8_t get_showdown() const {
    if (showdown == 2) {
      const BoardEvalState bs = BoardEvalState::from_board(cards + 4);
      const HandRank r0 = bs.eval_with(cards[0], cards[1]);
      const HandRank r1 = bs.eval_with(cards[2], cards[3]);
      showdown = r0 > r1 ? 1 : (r0 < r1 ? -1 : 0);
    }
    return showdown;
  }
};

class Dealer {
 public:
  virtual ~Dealer() = default;
  virtual int num_buckets(int street) const = 0;
  virtual Deal deal(std::mt19937_64& rng) const = 0;
  // Non-null when backed directly by a CardAbstraction (enables zero-overhead LazyDeal path).
  virtual const CardAbstraction* fast_abstraction() const { return nullptr; }
};

using BucketFn = std::function<uint16_t(int street, const Card hole[2], const Card* board)>;

// Deals seat-0 hole, seat-1 hole and a 5-card board; buckets via BucketFn.
class HunlDealer : public Dealer {
 public:
  HunlDealer(BucketFn bucket, std::array<int, 4> num_buckets,
             const CardAbstraction* fast_ca = nullptr);
  // The abstraction must outlive the dealer.
  static HunlDealer from_abstraction(const CardAbstraction& ca);

  int num_buckets(int street) const override { return num_buckets_[street]; }
  Deal deal(std::mt19937_64& rng) const override;
  const CardAbstraction* fast_abstraction() const override { return fast_ca_; }

  // cards[0..1] seat 0, [2..3] seat 1, [4..8] board.
  static void deal_cards(std::mt19937_64& rng, Card cards[9]);
  // Fast division-free bitmask rejection sampler using FastRng (no deck array).
  static inline void deal_cards_fast(FastRng& rng, Card cards[9]) {
    uint64_t used = 0;
    for (int i = 0; i < 9; ++i) {
      Card c;
      do {
        c = static_cast<Card>(rng.uniform_u32(kNumCards));
      } while (used & (uint64_t{1} << c));
      used |= uint64_t{1} << c;
      cards[i] = c;
    }
  }

 private:
  BucketFn bucket_;
  std::array<int, 4> num_buckets_;
  const CardAbstraction* fast_ca_ = nullptr;
};

}  // namespace pk
