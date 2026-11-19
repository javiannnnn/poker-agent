#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "abstraction/features.h"
#include "abstraction/indexer.h"

namespace pk {

// River EHS for every river index, quantised to uint16 (value = round(ehs * 65535)).
// Holds a pointer to the indexer: the indexer must outlive the table.
class RiverEhsTable {
 public:
  // Computes indices [begin, min(end, size)); others stay 0.
  static RiverEhsTable build(const HandIndexer& ix, int threads, uint64_t begin = 0,
                             uint64_t end = UINT64_MAX);
  static RiverEhsTable load(const std::filesystem::path& path, const HandIndexer& ix);
  void save(const std::filesystem::path& path) const;

  float at(uint64_t river_index) const { return values_[river_index] / 65535.0f; }
  float lookup(const Card hole[2], const Card board[5]) const {
    return at(ix_->index(3, hole, board));
  }
  RiverEhsFn as_fn() const;

 private:
  explicit RiverEhsTable(const HandIndexer& ix) : ix_(&ix), values_(ix.size(3)) {}
  const HandIndexer* ix_;
  std::vector<uint16_t> values_;
};

}  // namespace pk
