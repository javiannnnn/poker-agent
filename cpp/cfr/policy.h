#pragma once

#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "cfr/betting.h"
#include "engine/equity.h"
#include "engine/game.h"

namespace pk {

// Pseudo-harmonic mapping (Ganzfried & Sandholm 2013): probability that a real bet
// of pot fraction x, with A <= x <= B, is treated as the smaller tree size A.
double translate_low_prob(double A, double B, double x);

struct OffTreeTranslationInfo {
  bool triggered = false;
  std::string real_token;
  double real_frac = 0.0;
  double low_frac = 0.0;
  int low_to = 0;
  double low_prob = 0.0;
  double high_frac = 0.0;
  int high_to = 0;
  double high_prob = 0.0;
};

struct BlueprintInspection {
  uint32_t node_id = 0;
  uint16_t bucket_id = 0;
  int num_buckets = 0;
  bool fallback = false;
  OffTreeTranslationInfo translation;
  std::vector<std::pair<Action, float>> raw_probs;
  std::vector<std::pair<Action, float>> probs;
};

struct ActionRolloutStats {
  Action action;
  double ev_bb = 0.0;
  double win_pct = 0.0;
  double fold_eq_pct = 0.0;
  double showdown_eq_pct = 0.0;
};

struct BlueprintRiverNode {
  int player = -1;  // -1 terminal
  int folder = -1;  // terminal by fold: seat that folded
  int contrib[2] = {0, 0};
  uint32_t bp_node = 0;
  std::vector<int> children;
  std::vector<Action::Kind> action_kinds;
};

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
  // Like range_probs, but when an off-tree bet `a` is not present in the mapped real
  // actions, blends the two bracketing tree bet sizes via pseudo-harmonic translation.
  std::vector<float> translated_range_probs(const HandState& real, const Card* board,
                                            const Action& a) const;
  // Samples from action_probs with `rng`.
  Action act(const HandState& real, const Card hole[2], const Card* board, std::mt19937_64& rng) const;
  BlueprintInspection inspect(const HandState& real, const Card hole[2], const Card* board) const;
  std::vector<ActionRolloutStats> rollout_action_evs(const HandState& real, const Card hole[2],
                                                     const Card* board,
                                                     const std::vector<float>& opp_range,
                                                     int num_rollouts, uint64_t seed) const;
  void set_purify_threshold(float threshold) { purify_threshold_ = threshold; }
  float purify_threshold() const { return purify_threshold_; }
  uint32_t locate(const HandState& real) const;
  const Node& node(uint32_t n) const;
  size_t strategy_bytes() const;

  uint16_t river_bucket(const Card hole[2], const Card board[5]) const;
  uint16_t river_bucket_unchecked(const Card hole[2], const Card board[5]) const;
  uint16_t turn_bucket_unchecked(const Card hole[2], const Card board[4]) const;
  const void* abstraction_identity() const;
  std::vector<BlueprintRiverNode> river_subtree(const HandState& real) const;
  std::vector<BlueprintRiverNode> turn_subtree(const HandState& real) const;
  void average_strategy_into(uint32_t bp_node, uint16_t bucket, float* out) const;

 private:
  struct Impl;
  explicit BlueprintPolicy(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
  float purify_threshold_ = 0.01f;
};

}  // namespace pk
