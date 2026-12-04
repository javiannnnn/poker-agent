#include "cfr/dealer.h"

#include <numeric>
#include <utility>

#include "abstraction/card_abstraction.h"
#include "engine/eval.h"

namespace pk {
namespace {
constexpr int kBoardLen[4] = {0, 3, 4, 5};
}

uint16_t LazyDeal::compute_bucket(int p, int s) const {
  const uint16_t b = ca->bucket_unchecked(s, cards + 2 * p, s ? cards + 4 : nullptr);
  bucket[p][s] = b;
  return b;
}

int8_t LazyDeal::compute_showdown() const {
  const BoardEvalState bs = BoardEvalState::from_board(cards + 4);
  const HandRank r0 = bs.eval_with(cards[0], cards[1]);
  const HandRank r1 = bs.eval_with(cards[2], cards[3]);
  showdown = r0 > r1 ? 1 : (r0 < r1 ? -1 : 0);
  return showdown;
}

HunlDealer::HunlDealer(BucketFn bucket, std::array<int, 4> num_buckets,
                       const CardAbstraction* fast_ca)
    : bucket_(std::move(bucket)), num_buckets_(num_buckets), fast_ca_(fast_ca) {}

HunlDealer HunlDealer::from_abstraction(const CardAbstraction& ca) {
  return HunlDealer(
      [&ca](int street, const Card hole[2], const Card* board) {
        return ca.bucket(street, hole, board);
      },
      {ca.num_buckets(0), ca.num_buckets(1), ca.num_buckets(2), ca.num_buckets(3)}, &ca);
}

void HunlDealer::deal_cards(std::mt19937_64& rng, Card cards[9]) {
  Card deck[kNumCards];
  std::iota(deck, deck + kNumCards, Card{0});
  for (int i = 0; i < 9; ++i) {
    std::uniform_int_distribution<int> pick(i, kNumCards - 1);
    std::swap(deck[i], deck[pick(rng)]);
    cards[i] = deck[i];
  }
}

Deal HunlDealer::deal(std::mt19937_64& rng) const {
  Card c[9];
  deal_cards(rng, c);
  const Card* board = c + 4;
  Deal d{};
  for (int p = 0; p < 2; ++p)
    for (int s = 0; s < 4; ++s) d.bucket[p][s] = bucket_(s, c + 2 * p, kBoardLen[s] ? board : nullptr);
  const BoardEvalState bs = BoardEvalState::from_board(board);
  const HandRank r0 = bs.eval_with(c[0], c[1]), r1 = bs.eval_with(c[2], c[3]);
  d.showdown = r0 > r1 ? 1 : (r0 < r1 ? -1 : 0);
  return d;
}

}  // namespace pk
