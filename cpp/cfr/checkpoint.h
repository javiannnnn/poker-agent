#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "cfr/betting.h"
#include "cfr/mccfr.h"

namespace pk {

struct CheckpointSnapshot {
  uint64_t iteration = 0;
  uint64_t discounts = 0;
  std::vector<std::string> rng_states;
  std::vector<int64_t> hi_regrets;
};

CheckpointSnapshot capture_snapshot(const MccfrTrainer& trainer);

// Binary checkpoint: magic PKCFR003, tree fingerprint, abstraction meta text,
// iteration, discounts, per-thread RNG states, split regrets (int64 hi / int32 lo),
// and uint64 strategy sums (bucket-major). Written to <file>.tmp then renamed.
void save_checkpoint(const std::filesystem::path& file, const MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta);

bool save_checkpoint_streaming(const std::filesystem::path& file, const CheckpointSnapshot& snap,
                               const MccfrTrainer& trainer, const BettingTree& tree,
                               const std::string& abstraction_meta,
                               const std::atomic<bool>* cancel = nullptr);

// Throws std::runtime_error on bad magic, different tree/abstraction, size mismatch or
// truncation; on any failure the trainer is left unchanged. Reads v1, v2 and v3 files
// (v1/v2 node-major float/double tables are transposed automatically on load).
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
