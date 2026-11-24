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

const std::vector<Combo>& combos() {
  static const std::vector<Combo> all = [] {
    std::vector<Combo> v;
    for (int a = 0; a < kNumCards; ++a)
      for (int b = a + 1; b < kNumCards; ++b) v.push_back({{static_cast<Card>(a), static_cast<Card>(b)}});
    return v;
  }();
  return all;
}

double equity_vs_range(const Card hole[2], const std::vector<Card>& board,
                       const std::vector<double>& weights) {
  if (board.size() < 3 || board.size() > 5) throw std::invalid_argument("board must have 3..5 cards");
  if (weights.size() != kNumCombos) throw std::invalid_argument("weights must have 1326 entries");
  CardMask used = card_bit(hole[0]) | card_bit(hole[1]);
  for (Card c : board) used |= card_bit(c);
  std::vector<int> live;  // opponent combos with weight that don't clash with hole/board
  for (int i = 0; i < kNumCombos; ++i) {
    const Combo& k = combos()[i];
    if (weights[i] > 0 && !(used & (card_bit(k.c[0]) | card_bit(k.c[1])))) live.push_back(i);
  }
  if (live.empty()) throw std::invalid_argument("range is empty");
  std::vector<Card> deck;
  for (int c = 0; c < kNumCards; ++c)
    if (!(used & card_bit(static_cast<Card>(c)))) deck.push_back(static_cast<Card>(c));

  Card hero[7], opp[7];
  for (size_t i = 0; i < board.size(); ++i) hero[i] = opp[i] = board[i];
  hero[5] = hole[0];
  hero[6] = hole[1];
  double score = 0, total = 0;
  auto showdown = [&](CardMask runout) {
    const HandRank h = eval7(hero);
    for (int i : live) {
      const Combo& k = combos()[i];
      if (runout & (card_bit(k.c[0]) | card_bit(k.c[1]))) continue;
      opp[5] = k.c[0];
      opp[6] = k.c[1];
      const HandRank v = eval7(opp);
      score += weights[i] * (h > v ? 1.0 : (h == v ? 0.5 : 0.0));
      total += weights[i];
    }
  };
  const size_t n = board.size(), d = deck.size();
  if (n == 5) {
    showdown(0);
  } else if (n == 4) {
    for (size_t r = 0; r < d; ++r) {
      hero[4] = opp[4] = deck[r];
      showdown(card_bit(deck[r]));
    }
  } else {
    for (size_t t = 0; t < d; ++t)
      for (size_t r = t + 1; r < d; ++r) {
        hero[3] = opp[3] = deck[t];
        hero[4] = opp[4] = deck[r];
        showdown(card_bit(deck[t]) | card_bit(deck[r]));
      }
  }
  if (total <= 0) throw std::invalid_argument("range is empty after removing blocked combos");
  return score / total;
}

}  // namespace pk
