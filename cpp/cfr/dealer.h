#pragma once

#include <array>
#include <cstdint>
#include <random>

namespace pk {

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

}  // namespace pk
