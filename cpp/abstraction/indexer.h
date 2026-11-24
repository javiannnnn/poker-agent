#pragma once

#include <cstdint>
#include <memory>

#include "engine/cards.h"

namespace pk {

// Dense, suit-isomorphic index of (hole, board) per street, backed by Waugh's
// hand-isomorphism indexer. Streets 0..3 have boards of 0/3/4/5 cards.
// Hole and board are separate rounds: they are never interchangeable.
class HandIndexer {
 public:
  HandIndexer();
  ~HandIndexer();
  HandIndexer(HandIndexer&&) noexcept;
  HandIndexer& operator=(HandIndexer&&) noexcept;
  HandIndexer(const HandIndexer&) = delete;
  HandIndexer& operator=(const HandIndexer&) = delete;

  uint64_t size(int street) const;
  uint64_t index(int street, const Card hole[2], const Card* board) const;
  // Fast path for already-validated cards (no range/duplicate checks).
  uint64_t index_unchecked(int street, const Card hole[2], const Card* board) const;
  void unindex(int street, uint64_t idx, Card hole[2], Card* board) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pk
