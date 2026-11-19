#include "engine/equity.h"

#include <random>
#include <stdexcept>
#include <utility>

#include "engine/eval.h"

namespace pk {

double equity_vs_random(const Card hole[2], const std::vector<Card>& board, int iters,
                        uint64_t seed) {
  if (board.size() > 5) throw std::invalid_argument("board has more than 5 cards");
  if (iters <= 0) throw std::invalid_argument("iters must be positive");

  CardMask used = card_bit(hole[0]) | card_bit(hole[1]);
  for (Card c : board) used |= card_bit(c);
  std::vector<Card> deck;
  for (int c = 0; c < kNumCards; ++c)
    if (!(used & card_bit(static_cast<Card>(c)))) deck.push_back(static_cast<Card>(c));

  const int missing = 5 - static_cast<int>(board.size());
  const int draw = 2 + missing;
  std::mt19937_64 rng(seed);
  Card hero[7], villain[7];
  for (size_t i = 0; i < board.size(); ++i) hero[i] = villain[i] = board[i];
  hero[5] = hole[0];
  hero[6] = hole[1];

  double score = 0;
  for (int it = 0; it < iters; ++it) {
    for (int i = 0; i < draw; ++i) {
      std::uniform_int_distribution<size_t> pick(i, deck.size() - 1);
      std::swap(deck[i], deck[pick(rng)]);
    }
    for (int i = 0; i < missing; ++i) hero[board.size() + i] = villain[board.size() + i] = deck[i];
    villain[5] = deck[missing];
    villain[6] = deck[missing + 1];
    const HandRank h = eval7(hero), v = eval7(villain);
    score += h > v ? 1.0 : (h == v ? 0.5 : 0.0);
  }
  return score / iters;
}

}  // namespace pk
