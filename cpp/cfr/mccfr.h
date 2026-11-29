#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "cfr/betting.h"
#include "cfr/dealer.h"
#include "cfr/fast_rng.h"

namespace pk {

struct MccfrConfig {
  uint64_t seed = 1;
  int threads = 1;
  uint64_t discount_every = 1'000'000;  // 0 disables discounting
  uint64_t discount_until = 50'000'000;
  // DCFR exponents: positive regrets * t^alpha/(t^alpha+1),
  // negative regrets * t^beta/(t^beta+1), strategy sums * (t/(t+1))^gamma.
  double dcfr_alpha = 1.5;
  double dcfr_beta = 0.5;
  double dcfr_gamma = 2.0;
  // Regret-based pruning (Brown & Sandholm): from iteration prune_after, a fraction prune_prob
  // of iterations skip the traverser's actions whose regret is below prune_threshold and that
  // regret matching plays with probability 0. Terminal children are never skipped.
  uint64_t prune_after = UINT64_MAX;  // never
  float prune_threshold = -3e8f;
  std::array<float, 4> prune_thresholds = {
      std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN(),
      std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
  double prune_prob = 0.95;
  // Average-strategy updates happen on 1/strategy_every of iterations, weighted by
  // strategy_every (unbiased; fewer contended writes). 1 = every iteration.
  uint32_t strategy_every = 1;
  // On-the-fly strategy weighting: 0.0 keeps legacy discount() sweeping strategy_sums_;
  // > 0.0 weights strategy_sums_ by (1 + iter / strategy_weight_period)^strategy_weight_gamma
  // and skips strategy_sums_ in discount().
  double strategy_weight_gamma = 0.0;
  uint64_t strategy_weight_period = 100'000'000;
};

// Fixed-point scales used internally by MccfrTrainer.
// Streets 0..1 (preflop/flop): int64_t regrets (scale 256 -> 1/256 chip, zero float32 freeze).
// Streets 2..3 (turn/river):   int32_t regrets (scale 1 -> 1 chip, floored at -1.5e9).
// All streets strategy sums:   uint64_t (scale 65536 -> wait-free LOCK XADD, zero overflow).
constexpr int64_t kHiRegretScale = 256;
constexpr int64_t kLoRegretScale = 1;
constexpr double kSumScale = 65536.0;
constexpr int32_t kLoRegretFloor = -1'500'000'000;
constexpr int32_t kLoRegretCeil = 1'500'000'000;

// External-sampling MCCFR with linear discounting.
// Memory layout is bucket-major per street: [street][bucket][local_node_offset + action],
// making each DFS subgame contiguous in memory for a fixed bucket.
// The tree and dealer must outlive the trainer.
class MccfrTrainer {
 public:
  MccfrTrainer(const BettingTree& tree, const Dealer& dealer, MccfrConfig cfg);
  ~MccfrTrainer();
  MccfrTrainer(const MccfrTrainer&) = delete;
  MccfrTrainer& operator=(const MccfrTrainer&) = delete;

  void run(uint64_t iterations);
  // Thread-safe early stop (e.g. from SIGTERM handler): stops workers at next batch boundary.
  void request_stop() { stop_requested_.store(true, std::memory_order_relaxed); }
  void clear_stop() { stop_requested_.store(false, std::memory_order_relaxed); }

  uint64_t iteration() const { return iteration_; }
  uint64_t discounts() const { return discounts_; }
  size_t num_infoset_actions() const { return total_ia_; }
  size_t hi_count() const { return hi_count_; }
  size_t lo_count() const { return lo_count_; }
  size_t memory_bytes() const {
    return hi_regrets_.size() * sizeof(int64_t) + lo_regrets_.size() * sizeof(int32_t) +
           strategy_sums_.size() * sizeof(uint64_t);
  }
  size_t infoset_index(uint32_t node, uint16_t bucket) const;

  std::vector<float> current_strategy(uint32_t node, uint16_t bucket) const;
  std::vector<float> average_strategy(uint32_t node, uint16_t bucket) const;
  void average_strategy_into(uint32_t node, uint16_t bucket, float* out) const;
  size_t count_nonfinite() const { return 0; }
  // Frees regret tables (read-only use, e.g. a playing policy). run() then throws.
  void release_regrets();

  // Direct test/checkpoint helpers (global bucket-major index).
  double get_regret_chips(size_t global_idx) const;
  void set_regret_chips(size_t global_idx, double chips);
  double get_strategy_sum(size_t global_idx) const;
  void set_strategy_sum(size_t global_idx, double val);

  // Raw state for checkpoints (v3).
  std::vector<int64_t>& hi_regrets() { return hi_regrets_; }
  std::vector<int32_t>& lo_regrets() { return lo_regrets_; }
  std::vector<uint64_t>& strategy_sums() { return strategy_sums_; }
  const std::vector<int64_t>& hi_regrets() const { return hi_regrets_; }
  const std::vector<int32_t>& lo_regrets() const { return lo_regrets_; }
  const std::vector<uint64_t>& strategy_sums() const { return strategy_sums_; }

  std::vector<std::string> rng_states() const;
  void restore(uint64_t iteration, uint64_t discounts, const std::vector<std::string>& rng_states);
  const MccfrConfig& config() const { return cfg_; }
  bool using_preflop_buffer() const { return use_pre_buf_; }
  bool will_discount_in(uint64_t count) const;

  // Exposed for v1/v2 checkpoint transpose.
  int num_buckets(int street) const { return num_buckets_[street]; }

 private:
  struct TrainNode {
    int8_t player = -1;
    uint8_t street = 0;
    uint8_t num_actions = 0;
    uint8_t flags = 0;  // bit 0: fold_terminal, bit 1: folder==1, bit 2: action 0 is fold terminal
    uint16_t non_terminal_mask = 0;
    uint32_t first_child = 0;
    int32_t contrib[2] = {0, 0};
    uint32_t local_offset = 0;  // action offset within street's bucket slice
  };

  struct Pass {
    int traverser;
    bool prune;
    double strategy_weight;
  };

  struct PendingRegret {
    size_t idx;
    int64_t delta;
    bool is_hi;
  };

  struct PreflopLocalBuf {
    std::vector<int64_t> reg;
    std::vector<uint64_t> sum;
    std::vector<uint32_t> dirty_reg;
    std::vector<uint32_t> dirty_sum;
    std::vector<uint8_t> mark_reg;
    std::vector<uint8_t> mark_sum;

    void init(size_t n) {
      reg.assign(n, 0);
      sum.assign(n, 0);
      mark_reg.assign(n, 0);
      mark_sum.assign(n, 0);
      dirty_reg.reserve(256);
      dirty_sum.reserve(256);
    }
  };

  struct DealPtrs {
    size_t base[2][4];  // global bucket-major base offset per (player, street); SIZE_MAX = unset
  };

  template <bool MultiThreaded, bool BufferRegrets, bool Lazy>
  float traverse(uint32_t n, const Pass& pass, const void* deal_ptr, DealPtrs& ptrs,
                 FastRng& rng, PreflopLocalBuf* pre_buf, PendingRegret* pending, int& n_pending);

  template <bool MultiThreaded>
  void flush_preflop(PreflopLocalBuf& buf);

  template <bool MultiThreaded>
  void add_regret_raw(size_t idx, int64_t delta, bool is_hi, PreflopLocalBuf* pre_buf);

  template <bool MultiThreaded>
  void add_sum_raw(size_t idx, uint64_t delta, bool is_preflop, PreflopLocalBuf* pre_buf);

  template <bool MultiThreaded>
  int64_t load_regret_raw(size_t idx, bool is_hi, const PreflopLocalBuf* pre_buf) const;

  inline double iter_strategy_weight(uint64_t i) const;
  void run_chunk(uint64_t count);
  void worker_body(int tid);
  void discount();
  void start_pool();
  void stop_pool();

  const BettingTree& tree_;
  const Dealer& dealer_;
  const CardAbstraction* fast_ca_ = nullptr;
  MccfrConfig cfg_;
  std::array<int64_t, 4> prune_thresh_raw_{};

  std::array<int, 4> num_buckets_{};
  std::array<size_t, 4> street_actions_{};
  std::array<size_t, 4> street_base_{};  // global offset where each street begins
  size_t preflop_count_ = 0;
  size_t hi_count_ = 0;  // streets 0 + 1
  size_t lo_count_ = 0;  // streets 2 + 3
  size_t total_ia_ = 0;

  std::vector<TrainNode> nodes_;
  std::vector<int64_t> hi_regrets_;      // streets 0..1
  std::vector<int32_t> lo_regrets_;      // streets 2..3
  std::vector<uint64_t> strategy_sums_;  // streets 0..3

  std::vector<FastRng> rngs_;
  std::vector<std::mt19937_64> legacy_rngs_;  // used only when dealer_.fast_abstraction() == nullptr
  std::vector<PreflopLocalBuf> pre_bufs_;
  bool use_pre_buf_ = false;

  uint64_t iteration_ = 0, discounts_ = 0;
  std::atomic<bool> stop_requested_{false};

  // Persistent worker pool state (active only when cfg_.threads > 1).
  std::vector<std::thread> pool_;
  std::mutex pool_mu_;
  std::condition_variable pool_cv_;
  std::condition_variable done_cv_;
  uint64_t job_gen_ = 0;
  int job_kind_ = 0;  // 0 = none, 1 = train, 2 = discount, 3 = shutdown
  uint64_t chunk_start_ = 0, chunk_end_ = 0;
  double discount_pos_ = 1.0;
  double discount_neg_ = 1.0;
  double discount_sum_ = 1.0;
  std::atomic<uint64_t> next_iter_{0};
  int active_workers_ = 0;
};

}  // namespace pk
