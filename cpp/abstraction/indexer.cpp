#include "abstraction/indexer.h"

#include <stdexcept>
#include <string>

// The vendored header is C11 (uses _Bool, no extern "C" guard).
#define _Bool bool
extern "C" {
#include "hand_index.h"
}
#undef _Bool

namespace pk {
namespace {
constexpr int kBoardLen[4] = {0, 3, 4, 5};

void check_street(int street) {
  if (street < 0 || street > 3) throw std::out_of_range("street " + std::to_string(street));
}

// Street 0 is one round (hole); later streets are two rounds (hole, whole board as a set).
uint_fast32_t last_round(int street) { return street == 0 ? 0 : 1; }
}  // namespace

// Waugh's card encoding is rank << 2 | suit, identical to ours, so no conversion.
struct HandIndexer::Impl {
  hand_indexer_t indexers[4];
};

HandIndexer::HandIndexer() : impl_(std::make_unique<Impl>()) {
  for (int s = 0; s < 4; ++s) {
    const uint8_t rounds[2] = {2, static_cast<uint8_t>(kBoardLen[s])};
    if (!hand_indexer_init(last_round(s) + 1, rounds, &impl_->indexers[s]))
      throw std::runtime_error("hand_indexer_init failed");
  }
}

HandIndexer::~HandIndexer() {
  if (impl_)
    for (auto& ix : impl_->indexers) hand_indexer_free(&ix);
}

HandIndexer::HandIndexer(HandIndexer&&) noexcept = default;
HandIndexer& HandIndexer::operator=(HandIndexer&&) noexcept = default;

uint64_t HandIndexer::size(int street) const {
  check_street(street);
  return hand_indexer_size(&impl_->indexers[street], last_round(street));
}

uint64_t HandIndexer::index(int street, const Card hole[2], const Card* board) const {
  check_street(street);
  uint8_t cards[7] = {hole[0], hole[1]};
  for (int i = 0; i < kBoardLen[street]; ++i) cards[2 + i] = board[i];
  CardMask seen = 0;
  for (int i = 0; i < 2 + kBoardLen[street]; ++i) {
    if (cards[i] >= kNumCards || (seen & card_bit(cards[i])))
      throw std::invalid_argument("invalid or duplicate card");
    seen |= card_bit(cards[i]);
  }
  return hand_index_last(&impl_->indexers[street], cards);
}

uint64_t HandIndexer::index_unchecked(int street, const Card hole[2], const Card* board) const {
  uint8_t cards[7] = {hole[0], hole[1]};
  const int nb = kBoardLen[street];
  for (int i = 0; i < nb; ++i) cards[2 + i] = board[i];
  return hand_index_last(&impl_->indexers[street], cards);
}

void HandIndexer::unindex(int street, uint64_t idx, Card hole[2], Card* board) const {
  check_street(street);
  uint8_t cards[7];
  if (idx >= size(street) || !hand_unindex(&impl_->indexers[street], last_round(street), idx, cards))
    throw std::out_of_range("index out of range");
  hole[0] = cards[0], hole[1] = cards[1];
  for (int i = 0; i < kBoardLen[street]; ++i) board[i] = cards[2 + i];
}

}  // namespace pk
