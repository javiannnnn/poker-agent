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

// Throws std::runtime_error on bad magic, different tree/abstraction, size mismatch or truncation.
void load_checkpoint(const std::filesystem::path& file, MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta);

}  // namespace pk
