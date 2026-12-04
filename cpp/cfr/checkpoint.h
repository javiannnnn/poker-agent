#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "cfr/betting.h"
#include "cfr/mccfr.h"

namespace pk {

// Read-only quantized average strategy table (uint16_t per infoset-action) loaded directly
// from a checkpoint without allocating or reading regret arrays.
class StrategyTable {
 public:
  uint64_t iteration() const { return iteration_; }
  size_t num_infoset_actions() const { return probs_.size(); }
  size_t memory_bytes() const { return probs_.size() * sizeof(uint16_t); }

  void average_strategy_into(uint32_t node, uint16_t bucket, float* out) const;
  std::vector<float> average_strategy(uint32_t node, uint16_t bucket) const;

 private:
  friend StrategyTable load_strategy_table(const std::filesystem::path& file,
                                           const BettingTree& tree,
                                           const std::array<int, 4>& num_buckets,
                                           const std::string& abstraction_meta);
  uint64_t iteration_ = 0;
  std::array<int, 4> num_buckets_{};
  std::array<std::array<size_t, 2>, 4> street_actions_{};
  std::array<std::array<size_t, 2>, 4> street_base_{};
  std::vector<uint32_t> local_offset_;
  std::vector<uint8_t> node_street_;
  std::vector<uint8_t> node_player_;
  std::vector<uint8_t> num_actions_;
  std::vector<uint16_t> probs_;
};

StrategyTable load_strategy_table(const std::filesystem::path& file, const BettingTree& tree,
                                  const std::array<int, 4>& num_buckets,
                                  const std::string& abstraction_meta);

struct CheckpointSnapshot {
  uint64_t iteration = 0;
  uint64_t discounts = 0;
  uint32_t hi_sum_shift = 0;
  uint32_t lo_sum_shift = 0;
  std::vector<std::string> rng_states;
  std::vector<int64_t> hi_regrets;
};

CheckpointSnapshot capture_snapshot(const MccfrTrainer& trainer);

// Binary checkpoint: magic PKCFR004, tree fingerprint, abstraction meta text,
// iteration, discounts, packed (hi_sum_shift << 32 | lo_sum_shift), per-thread RNG states,
// split regrets (int64 hi / int32 lo), and split strategy sums (uint64 hi / uint32 lo) in
// player-split bucket-major order. Written to <file>.tmp then renamed.
void save_checkpoint(const std::filesystem::path& file, const MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta);

bool save_checkpoint_streaming(const std::filesystem::path& file, const CheckpointSnapshot& snap,
                               const MccfrTrainer& trainer, const BettingTree& tree,
                               const std::string& abstraction_meta,
                               const std::atomic<bool>* cancel = nullptr);

// Throws std::runtime_error on bad magic, different tree/abstraction, size mismatch or
// truncation; on any failure the trainer is left unchanged. Reads v1, v2, v3 and v4 files
// (v1/v2 node-major and v3 mixed-player tables are transposed automatically on load).
void load_checkpoint(const std::filesystem::path& file, MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta);

// Writes dir/checkpoint.new.bin completely, then rotates checkpoint.bin -> checkpoint.prev.bin
// and installs the new file, so a crash at any point leaves a loadable checkpoint.
void save_rotating(const std::filesystem::path& dir, const MccfrTrainer& trainer,
                   const BettingTree& tree, const std::string& abstraction_meta);

bool save_rotating_streaming(const std::filesystem::path& dir, const CheckpointSnapshot& snap,
                             const MccfrTrainer& trainer, const BettingTree& tree,
                             const std::string& abstraction_meta,
                             const std::atomic<bool>* cancel = nullptr);

// Loads checkpoint.bin, falling back to checkpoint.prev.bin; returns the file used.
std::filesystem::path load_latest(const std::filesystem::path& dir, MccfrTrainer& trainer,
                                  const BettingTree& tree, const std::string& abstraction_meta);

}  // namespace pk
