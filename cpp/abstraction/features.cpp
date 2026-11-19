#include "abstraction/features.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

#include "abstraction/indexer.h"
#include "engine/equity.h"
#include "engine/eval.h"

namespace pk {
namespace {

CardMask mask_of(const Card* cards, int n) {
  CardMask m = 0;
  for (int i = 0; i < n; ++i) m |= card_bit(cards[i]);
  return m;
}

// Calls f(opponent_rank_score, a, b) for every live opponent pair; returns hero rank.
template <typename F>
void for_each_opponent(const Card hole[2], const Card board[5], F&& f) {
  Card hero[7] = {board[0], board[1], board[2], board[3], board[4], hole[0], hole[1]};
  const HandRank hr = eval7(hero);
  const CardMask dead = mask_of(hero, 7);
  Card opp[7] = {board[0], board[1], board[2], board[3], board[4]};
  for (int a = 0; a < kNumCards; ++a) {
    if (dead & card_bit(a)) continue;
    for (int b = a + 1; b < kNumCards; ++b) {
      if (dead & card_bit(b)) continue;
      opp[5] = static_cast<Card>(a);
      opp[6] = static_cast<Card>(b);
      const HandRank vr = eval7(opp);
      f(hr > vr ? 1.0 : (hr == vr ? 0.5 : 0.0), a, b);
    }
  }
}

int bin_of(float v) { return std::clamp(static_cast<int>(v * kHistBins), 0, kHistBins - 1); }

PreflopClusters compute_clusters() {
  HandIndexer ix;
  std::vector<std::pair<double, int>> by_equity;  // (equity, class)
  std::array<int, 169> weight{};
  for (int cls = 0; cls < 169; ++cls) {
    Card h[2];
    ix.unindex(0, cls, h, nullptr);
    by_equity.emplace_back(equity_vs_random(h, {}, 100000, 1), cls);
    weight[cls] = rank(h[0]) == rank(h[1]) ? 6 : (suit(h[0]) == suit(h[1]) ? 4 : 12);
  }
  std::sort(by_equity.begin(), by_equity.end());
  PreflopClusters pc{};
  double cum = 0;
  for (auto [eq, cls] : by_equity) {
    const int c = static_cast<int>((cum + weight[cls] / 2.0) * kNumOpponentClusters / 1326.0);
    pc.cluster_of_class[cls] = static_cast<uint8_t>(std::min(c, kNumOpponentClusters - 1));
    cum += weight[cls];
  }
  for (int a = 0; a < kNumCards; ++a)
    for (int b = 0; b < kNumCards; ++b) {
      if (a == b) continue;
      const Card h[2] = {static_cast<Card>(a), static_cast<Card>(b)};
      pc.cluster_of_pair[a * 52 + b] = pc.cluster_of_class[ix.index(0, h, nullptr)];
    }
  return pc;
}

}  // namespace

double river_ehs(const Card hole[2], const Card board[5]) {
  double score = 0;
  int n = 0;
  for_each_opponent(hole, board, [&](double s, int, int) { score += s, ++n; });
  return score / n;
}

const PreflopClusters& preflop_clusters() {
  static const PreflopClusters pc = compute_clusters();
  return pc;
}

std::array<float, kNumOpponentClusters> river_ochs(const Card hole[2], const Card board[5]) {
  const auto& pc = preflop_clusters();
  std::array<double, kNumOpponentClusters> score{};
  std::array<int, kNumOpponentClusters> count{};
  for_each_opponent(hole, board, [&](double s, int a, int b) {
    const int c = pc.cluster_of_pair[a * 52 + b];
    score[c] += s;
    ++count[c];
  });
  std::array<float, kNumOpponentClusters> out;
  for (int c = 0; c < kNumOpponentClusters; ++c)
    out[c] = count[c] ? static_cast<float>(score[c] / count[c]) : 0.5f;
  return out;
}

Histogram turn_histogram(const Card hole[2], const Card board[4], const RiverEhsFn& ehs) {
  Histogram h{};
  Card b[5] = {board[0], board[1], board[2], board[3]};
  const CardMask dead = mask_of(hole, 2) | mask_of(board, 4);
  int n = 0;
  for (int r = 0; r < kNumCards; ++r) {
    if (dead & card_bit(r)) continue;
    b[4] = static_cast<Card>(r);
    h[bin_of(ehs(hole, b))] += 1;
    ++n;
  }
  for (float& x : h) x /= n;
  return h;
}

Histogram flop_histogram(const Card hole[2], const Card board[3], const RiverEhsFn& ehs) {
  Histogram h{};
  Card b[5] = {board[0], board[1], board[2]};
  const CardMask dead = mask_of(hole, 2) | mask_of(board, 3);
  int n = 0;
  for (int t = 0; t < kNumCards; ++t) {
    if (dead & card_bit(t)) continue;
    for (int r = t + 1; r < kNumCards; ++r) {
      if (dead & card_bit(r)) continue;
      b[3] = static_cast<Card>(t);
      b[4] = static_cast<Card>(r);
      h[bin_of(ehs(hole, b))] += 1;
      ++n;
    }
  }
  for (float& x : h) x /= n;
  return h;
}

float emd(const float* a, const float* b, int bins) {
  float cdf_diff = 0, total = 0;
  for (int i = 0; i < bins; ++i) {
    cdf_diff += a[i] - b[i];
    total += std::fabs(cdf_diff);
  }
  return total;
}

}  // namespace pk
