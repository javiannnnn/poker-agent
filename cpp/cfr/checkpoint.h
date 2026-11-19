#pragma once

#include <filesystem>
#include <string>

#include "cfr/betting.h"
#include "cfr/mccfr.h"

namespace pk {

// Binary checkpoint: magic PKCFR001, tree fingerprint, abstraction meta text,
// iteration, discounts, per-thread RNG states, regrets, strategy sums.
// Written to <file>.tmp then renamed.
void save_checkpoint(const std::filesystem::path& file, const MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta);

// Throws std::runtime_error on bad magic, different tree/abstraction, size mismatch or
// truncation; on any failure the trainer is left unchanged. Reads v1 and v2 files.
void load_checkpoint(const std::filesystem::path& file, MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta);

// Writes dir/checkpoint.new.bin completely, then rotates checkpoint.bin -> checkpoint.prev.bin
// and installs the new file, so a crash at any point leaves a loadable checkpoint.
void save_rotating(const std::filesystem::path& dir, const MccfrTrainer& trainer,
                   const BettingTree& tree, const std::string& abstraction_meta);

// Loads checkpoint.bin, falling back to checkpoint.prev.bin; returns the file used.
std::filesystem::path load_latest(const std::filesystem::path& dir, MccfrTrainer& trainer,
                                  const BettingTree& tree, const std::string& abstraction_meta);

}  // namespace pk
