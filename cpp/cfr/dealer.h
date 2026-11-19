#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <random>

#include "engine/cards.h"

namespace pk {

class CardAbstraction;

// One chance outcome as the trainer sees it: each seat's bucket per street and
// the showdown result (+1 seat 0 wins, -1 seat 1 wins, 0 tie).
struct Deal {
  std::array<std::array<uint16_t, 4>, 2> bucket;
  int8_t showdown;
};

class Dealer {
 public:
  virtual ~Dealer() = default;
  virtual int num_buckets(int street) const = 0;
  virtual Deal deal(std::mt19937_64& rng) const = 0;
};

using BucketFn = std::function<uint16_t(int street, const Card hole[2], const Card* board)>;

// Deals seat-0 hole, seat-1 hole and a 5-card board; buckets via BucketFn.
class HunlDealer : public Dealer {
 public:
  HunlDealer(BucketFn bucket, std::array<int, 4> num_buckets);
  // The abstraction must outlive the dealer.
  static HunlDealer from_abstraction(const CardAbstraction& ca);

  int num_buckets(int street) const override { return num_buckets_[street]; }
  Deal deal(std::mt19937_64& rng) const override;

  // cards[0..1] seat 0, [2..3] seat 1, [4..8] board.
  static void deal_cards(std::mt19937_64& rng, Card cards[9]);

 private:
  BucketFn bucket_;
  std::array<int, 4> num_buckets_;
};

}  // namespace pk
