#pragma once

#include <filesystem>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include "cfr/betting.h"
#include "engine/equity.h"
#include "engine/game.h"

namespace pk {

// Pseudo-harmonic mapping (Ganzfried & Sandholm 2013): probability that a real bet
// of pot fraction x, with A <= x <= B, is treated as the smaller tree size A.
double translate_low_prob(double A, double B, double x);

// Plays a trained blueprint in the real game. Real histories are replayed onto the
// betting tree (off-tree bets translated); our tree actions are re-sized against the
// real pot. Every returned action is legal in the real state.
class BlueprintPolicy {
 public:
  static BlueprintPolicy load(const std::filesystem::path& blueprint_dir,
                              const std::filesystem::path& abstraction_dir,
                              const BettingAbstraction& betting);
  BlueprintPolicy(BlueprintPolicy&&) noexcept;
  ~BlueprintPolicy();

  // Deterministic: off-tree translation draws are seeded by the history itself, so a
  // hand keeps one consistent mapping across decisions.
  std::vector<std::pair<Action, float>> action_probs(const HandState& real, const Card hole[2],
                                                     const Card* board) const;
  // Probability, for each of the 1326 combos (engine combos() order), that the policy
  // holding that combo takes real action `a` here: the batch form of action_probs, for
  // range tracking. Combos clashing with `board` get 0. `a` must be a token action_probs
  // can return; anything else gets probability 0 everywhere.
  std::vector<float> range_probs(const HandState& real, const Card* board, const Action& a) const;
  // Samples from action_probs with `rng`.
  Action act(const HandState& real, const Card hole[2], const Card* board, std::mt19937_64& rng) const;
  uint32_t locate(const HandState& real) const;
  const Node& node(uint32_t n) const;
  size_t strategy_bytes() const;

 private:
  struct Impl;
  explicit BlueprintPolicy(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace pk
