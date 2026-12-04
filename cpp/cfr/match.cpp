#include "cfr/match.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <numeric>
#include <random>
#include <thread>
#include <vector>

#include "cfr/search_policy.h"
#include "engine/equity.h"
#include "engine/game.h"

namespace pk {
namespace {

constexpr int kBigBlind = 100;
constexpr int kBoardLen[4] = {0, 3, 4, 5};

uint64_t splitmix64(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

uint64_t hash_situation(uint64_t bot_seed, const Card hole[2], const Card* board, int board_len,
                        const HandState& st) {
  uint64_t h = splitmix64(bot_seed ^ (uint64_t(hole[0]) << 8) ^ uint64_t(hole[1]));
  for (int i = 0; i < board_len; ++i) {
    h = splitmix64(h ^ (uint64_t(board[i]) + uint64_t(i) * 64));
  }
  const std::string actions = st.action_string();
  for (unsigned char ch : actions) {
    h = (h ^ ch) * 0x100000001b3ULL;
  }
  return splitmix64(h ^ (uint64_t(st.street()) << 56));
}

Action passive_action(const LegalActions& legal) {
  return legal.check ? Action{Action::Check, 0} : Action{Action::Call, 0};
}

int pot_raise_to(const HandState& st, const LegalActions& legal) {
  const int street_max = st.street_committed(st.to_act()) + legal.call_amount;
  const int to = street_max + st.pot() + legal.call_amount;
  return std::max(legal.min_to, std::min(to, legal.max_to));
}

Action bot_act(const MatchBotSpec& spec, const SearchPolicy* search, const HandState& st,
               const Card hole[2], const Card* board, int board_len) {
  switch (spec.kind) {
    case MatchBotSpec::Kind::CheckCall:
      return passive_action(st.legal());
    case MatchBotSpec::Kind::PotBet: {
      const LegalActions legal = st.legal();
      return legal.bet ? Action{Action::Bet, pot_raise_to(st, legal)} : passive_action(legal);
    }
    case MatchBotSpec::Kind::Equity: {
      const LegalActions legal = st.legal();
      const uint64_t s = hash_situation(spec.seed, hole, board, board_len, st);
      std::vector<Card> bvec(board, board + board_len);
      const double eq = equity_vs_random(hole, bvec, spec.equity_iters, s);
      if (eq >= spec.equity_threshold && legal.bet) {
        return Action{Action::Bet, pot_raise_to(st, legal)};
      }
      if (legal.check) return Action{Action::Check, 0};
      const double pot_odds = static_cast<double>(legal.call_amount) /
                              static_cast<double>(st.pot() + legal.call_amount);
      return eq >= pot_odds ? Action{Action::Call, 0} : Action{Action::Fold, 0};
    }
    case MatchBotSpec::Kind::Blueprint: {
      std::mt19937_64 rng(hash_situation(spec.seed, hole, board, board_len, st));
      return spec.blueprint->act(st, hole, board_len ? board : nullptr, rng);
    }
    case MatchBotSpec::Kind::Search: {
      std::mt19937_64 rng(hash_situation(spec.seed, hole, board, board_len, st));
      return search->act(st, hole, board_len ? board : nullptr, rng);
    }
  }
  return Action{Action::Fold, 0};
}

int play_deal_cpp(const MatchBotSpec& a, const SearchPolicy* sa, const MatchBotSpec& b,
                  const SearchPolicy* sb, Seat a_seat, const Card cards[9]) {
  const Card* holes[2] = {cards, cards + 2};
  const Card* board = cards + 4;
  HandState st;
  while (!st.is_terminal()) {
    const Seat seat = st.to_act();
    const bool is_a = (seat == a_seat);
    const int sidx = static_cast<int>(seat);
    const int blen = kBoardLen[st.street()];
    Action act = bot_act(is_a ? a : b, is_a ? sa : sb, st, holes[sidx], board, blen);
    st.apply(act);
  }
  return st.net_chips(a_seat, holes[static_cast<int>(a_seat)],
                      holes[static_cast<int>(other(a_seat))], board);
}

void sample_deal(uint64_t seed, int deal_idx, Card out[9]) {
  std::array<Card, 52> deck;
  std::iota(deck.begin(), deck.end(), 0);
  std::mt19937_64 rng(splitmix64(seed ^ (static_cast<uint64_t>(deal_idx) * 0x9e3779b97f4a7c15ULL)));
  for (int i = 0; i < 9; ++i) {
    std::uniform_int_distribution<int> dist(i, 51);
    std::swap(deck[i], deck[dist(rng)]);
    out[i] = deck[i];
  }
}

}  // namespace

MirroredMatchResult play_mirrored_cpp(const MatchBotSpec& a, const MatchBotSpec& b, int deals,
                                      uint64_t seed, int threads) {
  MirroredMatchResult res;
  res.deals = deals;
  if (deals <= 0) return res;

  const int n_threads = std::max(1, std::min(threads, deals));
  std::vector<int64_t> pair_chips(deals, 0);
  std::atomic<int> next_deal{0};

  auto worker = [&]() {
    constexpr int kChunk = 4;
    while (true) {
      const int start = next_deal.fetch_add(kChunk, std::memory_order_relaxed);
      if (start >= deals) break;
      const int end = std::min(deals, start + kChunk);
      for (int d = start; d < end; ++d) {
        // Recreate SearchPolicy per deal so turn/river/range caches are shared across
        // both mirrored seats of this deal without growing unboundedly over 100k+ deals.
        std::unique_ptr<SearchPolicy> sa, sb;
        std::shared_ptr<TurnBoardCache> cache_a, cache_b;
        if (a.kind == MatchBotSpec::Kind::Search) {
          cache_a = std::make_shared<TurnBoardCache>();
          sa = std::make_unique<SearchPolicy>(*a.blueprint, a.river_cfg, a.turn_cfg, a.flop_cfg);
          sa->set_turn_board_cache(cache_a);
        }
        if (b.kind == MatchBotSpec::Kind::Search) {
          if (cache_a &&
              a.blueprint->abstraction_identity() == b.blueprint->abstraction_identity()) {
            cache_b = cache_a;
          } else {
            cache_b = std::make_shared<TurnBoardCache>();
          }
          sb = std::make_unique<SearchPolicy>(*b.blueprint, b.river_cfg, b.turn_cfg, b.flop_cfg);
          sb->set_turn_board_cache(cache_b);
        }
        Card cards[9];
        sample_deal(seed, d, cards);
        const int64_t c0 = play_deal_cpp(a, sa.get(), b, sb.get(), Seat::BigBlind, cards);
        const int64_t c1 = play_deal_cpp(a, sa.get(), b, sb.get(), Seat::SmallBlind, cards);
        pair_chips[d] = c0 + c1;
      }
    }
  };

  if (n_threads == 1) {
    worker();
  } else {
    std::vector<std::thread> pool;
    pool.reserve(n_threads);
    for (int t = 0; t < n_threads; ++t) pool.emplace_back(worker);
    for (auto& th : pool) th.join();
  }

  int64_t total_chips = 0;
  double sum_bb = 0.0;
  for (int64_t c : pair_chips) {
    total_chips += c;
    sum_bb += static_cast<double>(c) / kBigBlind;
  }
  res.a_chips = total_chips;
  res.bb_per_100 = (sum_bb / (2.0 * deals)) * 100.0;
  if (deals <= 1) {
    res.ci95 = std::numeric_limits<double>::infinity();
    return res;
  }
  const double mean_bb = sum_bb / deals;
  double var = 0.0;
  for (int64_t c : pair_chips) {
    const double d = static_cast<double>(c) / kBigBlind - mean_bb;
    var += d * d;
  }
  const double stdev = std::sqrt(var / (deals - 1));
  res.ci95 = 1.96 * stdev / std::sqrt(static_cast<double>(deals)) * 50.0;
  return res;
}

}  // namespace pk
