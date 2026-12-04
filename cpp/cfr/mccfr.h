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
#include "cfr/huge_alloc.h"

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
  // Optional per-street pot-scaled prune thresholds: when finite (> 0), node n's threshold is
  // -prune_pot_scales[street] * max(pot(n), 200) chips; <= 0 disables pruning on that street.
  std::array<float, 4> prune_pot_scales = {
      std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN(),
      std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
  // Progressive discounting: spaces discounts as 1x every (0..20*every), 5x every (20..200*every),
  // 20x every thereafter so DCFR stays active across multi-trillion runs at negligible cost.
  bool discount_progressive = false;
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
// Streets 0..1 (preflop/flop): int64_t regrets (scale 256 -> 1/256 chip),
//                              uint64_t sums (scale 65536 / 2^hi_sum_shift, global >>1 at 2^62).
// Streets 2..3 (turn/river):   int32_t regrets (scale 1 -> 1 chip, floored at -1.5e9),
//                              uint32_t sums (scale 256 / 2^lo_sum_shift, global >>1 rescaling at 2^31).
constexpr int64_t kHiRegretScale = 256;
constexpr int64_t kLoRegretScale = 1;
constexpr double kSumScale = 65536.0;
constexpr uint64_t kHiSumRescaleThreshold = uint64_t{1} << 62;
constexpr double kLoSumScale = 256.0;
constexpr uint32_t kLoSumRescaleThreshold = 0x80000000u;
constexpr int32_t kLoRegretFloor = -1'500'000'000;
constexpr int32_t kLoRegretCeil = 1'500'000'000;

// External-sampling MCCFR with discounted regrets and player-split bucket-major layout:
// [street][player][bucket][local_player_offset + action], keeping each player's DFS
// subgame contiguous in memory without interleaving the opponent's nodes.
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
           hi_sums_.size() * sizeof(uint64_t) + lo_sums_.size() * sizeof(uint32_t);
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

  // Raw state for checkpoints (v4).
  HugeVector<int64_t>& hi_regrets() { return hi_regrets_; }
  HugeVector<int32_t>& lo_regrets() { return lo_regrets_; }
  HugeVector<uint64_t>& hi_sums() { return hi_sums_; }
  HugeVector<uint32_t>& lo_sums() { return lo_sums_; }
  const HugeVector<int64_t>& hi_regrets() const { return hi_regrets_; }
  const HugeVector<int32_t>& lo_regrets() const { return lo_regrets_; }
  const HugeVector<uint64_t>& hi_sums() const { return hi_sums_; }
  const HugeVector<uint32_t>& lo_sums() const { return lo_sums_; }
  uint32_t hi_sum_shift() const { return hi_sum_shift_; }
  void set_hi_sum_shift(uint32_t shift) { hi_sum_shift_ = shift; }
  uint32_t lo_sum_shift() const { return lo_sum_shift_; }
  void set_lo_sum_shift(uint32_t shift) { lo_sum_shift_ = shift; }

  std::vector<std::string> rng_states() const;
  void restore(uint64_t iteration, uint64_t discounts, const std::vector<std::string>& rng_states);
  const MccfrConfig& config() const { return cfg_; }
  bool using_preflop_buffer() const { return use_pre_buf_; }
  bool will_discount_in(uint64_t count) const;
  void set_defer_sum_rescale(bool defer) { defer_sum_rescale_ = defer; }

  // Exposed for v1/v2 checkpoint transpose.
  int num_buckets(int street) const { return num_buckets_[street]; }

 private:
  // Compact 16-byte node (4 per 64B cache line, zero cache-line straddling).
  // Compact HUNL mode stores decision nodes only:
  //   fc_lo_pot: [0..23] first non-terminal child, [24..47] local_offset, [48..63] pot (200..65535).
  // Non-compact fallback mode stores all nodes:
  //   fc_lo_pot: [0..31] first_child / term contrib[0], [32..63] local_offset / term contrib[1].
  // meta bits: [0..15] non_terminal_mask, [16..20] flags, [21..25] num_actions,
  //            [26..27] street, [28..29] player_code (0=P0, 1=P1, 2=terminal),
  //            [30..31] nt_shift (leading terminal children count in compact mode).
  // flags: bit 0 = fold_terminal, bit 1 = folder==1,
  //        bit 2 = action 0 is fold terminal (-fold_contrib),
  //        bit 3 = action 0 is showdown terminal (±call_contrib),
  //        bit 4 = action 1 is showdown terminal (±call_contrib).
  struct TrainNode {
    uint64_t fc_lo_pot = 0;
    uint32_t meta = 0;
    uint16_t fold_contrib = 0;  // decision: acting player's contrib on action 0 fold
    uint16_t call_contrib = 0;  // decision: equalized contrib on action 0/1 showdown

    inline int player() const {
      const uint32_t c = (meta >> 28) & 3u;
      return c == 2u ? -1 : static_cast<int>(c);
    }
    inline int street() const { return static_cast<int>((meta >> 26) & 3u); }
    inline int num_actions() const { return static_cast<int>((meta >> 21) & 31u); }
    inline uint32_t flags() const { return (meta >> 16) & 31u; }
    inline uint16_t non_terminal_mask() const { return static_cast<uint16_t>(meta & 0xFFFFu); }
    inline uint32_t nt_shift() const { return meta >> 30; }
    template <bool Compact>
    inline uint32_t first_child() const {
      if constexpr (Compact) return static_cast<uint32_t>(fc_lo_pot & 0xFFFFFFull);
      return static_cast<uint32_t>(fc_lo_pot);
    }
    template <bool Compact>
    inline uint32_t local_offset() const {
      if constexpr (Compact) return static_cast<uint32_t>((fc_lo_pot >> 24) & 0xFFFFFFull);
      return static_cast<uint32_t>(fc_lo_pot >> 32);
    }
    inline uint16_t pot() const { return static_cast<uint16_t>(fc_lo_pot >> 48); }
    inline int32_t term_contrib(int seat) const {
      return static_cast<int32_t>(seat == 0 ? (fc_lo_pot & 0xFFFFFFFFull) : (fc_lo_pot >> 32));
    }
  };
  static_assert(sizeof(TrainNode) == 16, "TrainNode must fit in 16 bytes");

  struct PendingRegret {
    uint32_t idx;
    int32_t delta;
  };
  static_assert(sizeof(PendingRegret) == 8, "PendingRegret must fit in 8 bytes");

  struct alignas(64) PreflopLocalBuf {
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

  struct TraverseCtx {
    const void* deal_ptr;
    DealPtrs ptrs;
    FastRng* rng;
    PreflopLocalBuf* pre_buf;
    PendingRegret* pending;
    int n_pending;
    int traverser;
    bool prune;
    bool update_strategy;
    double sw_hi;
    double sw_lo;
  };

  template <bool MultiThreaded, bool BufferRegrets, bool Lazy, bool Compact>
  float traverse_hi(uint32_t n, TraverseCtx& ctx);

  template <bool MultiThreaded, bool BufferRegrets, bool Lazy, bool Compact>
  float traverse_lo(uint32_t n, TraverseCtx& ctx);

  template <bool MultiThreaded>
  [[gnu::noinline]] void update_hi_strategy(size_t base, bool is_preflop, int na, const int64_t* pos,
                                            int64_t pos_sum, int pos_count, int last_pos,
                                            double sw_hi, PreflopLocalBuf* pre_buf);

  template <bool MultiThreaded>
  [[gnu::noinline]] void update_lo_strategy(size_t base, int na, const int32_t* pos,
                                            int64_t pos_sum, int pos_count, int last_pos,
                                            double sw_lo);

  template <bool MultiThreaded>
  void flush_preflop(PreflopLocalBuf& buf);

  template <bool MultiThreaded>
  void add_regret_raw(size_t idx, int64_t delta, bool is_hi, PreflopLocalBuf* pre_buf);

  template <bool MultiThreaded>
  void add_hi_sum_raw(size_t idx, uint64_t delta, bool is_preflop, PreflopLocalBuf* pre_buf);

  template <bool MultiThreaded>
  void add_lo_sum_raw(size_t idx, uint32_t delta);

  inline double iter_strategy_weight(uint64_t i) const;
  uint64_t next_discount_iter(uint64_t iter) const;
  template <bool MultiThreaded, bool CheckStop, bool Compact>
  uint64_t run_fast_range(uint64_t b0, uint64_t b1, FastRng& rng, PreflopLocalBuf* pre_buf,
                          PendingRegret* pending, uint64_t& since_flush);
  template <bool MultiThreaded, bool CheckStop>
  uint64_t run_range(uint64_t b0, uint64_t b1, FastRng& rng, std::mt19937_64& lrng,
                     PreflopLocalBuf* pre_buf, PendingRegret* pending, uint64_t& since_flush);
  void run_chunk(uint64_t count);
  void worker_body(int tid);
  void discount();
  void rescale_hi_sums();
  void rescale_lo_sums();
  void start_pool();
  void stop_pool();

  const BettingTree& tree_;
  const Dealer& dealer_;
  const CardAbstraction* fast_ca_ = nullptr;
  MccfrConfig cfg_;
  std::array<int64_t, 4> prune_thresh_raw_{};
  std::array<int64_t, 4> prune_pot_mul_256_{};
  std::array<bool, 4> use_pot_prune_{};
  std::vector<int64_t> node_prune_thresh_;
  std::array<std::array<std::vector<int64_t>, 2>, 4> local_prune_thresh_;
  bool use_node_prune_thresh_ = false;
  bool compact_tree_ = false;
  uint32_t root_node_ = 0;

  std::array<int, 4> num_buckets_{};
  std::array<std::array<size_t, 2>, 4> street_actions_{};  // [street][player]
  std::array<std::array<size_t, 2>, 4> street_base_{};     // [street][player]
  size_t preflop_count_ = 0;
  size_t hi_count_ = 0;  // streets 0 + 1
  size_t lo_count_ = 0;  // streets 2 + 3
  size_t total_ia_ = 0;

  std::vector<TrainNode> nodes_;
  std::vector<uint32_t> tree_to_compact_;
  HugeVector<int64_t> hi_regrets_;   // streets 0..1
  HugeVector<int32_t> lo_regrets_;   // streets 2..3
  HugeVector<uint64_t> hi_sums_;     // streets 0..1
  HugeVector<uint32_t> lo_sums_;     // streets 2..3
  uint32_t hi_sum_shift_ = 0;
  uint32_t lo_sum_shift_ = 0;
  bool defer_sum_rescale_ = false;
  std::atomic<bool> hi_sum_needs_rescale_{false};
  std::atomic<bool> lo_sum_needs_rescale_{false};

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
  int job_kind_ = 0;  // 0 = none, 1 = train, 2 = discount, 3 = shutdown, 4 = rescale_lo, 5 = rescale_hi
  uint64_t chunk_start_ = 0, chunk_end_ = 0;
  double discount_pos_ = 1.0;
  double discount_neg_ = 1.0;
  double discount_sum_ = 1.0;
  std::atomic<uint64_t> next_iter_{0};
  int active_workers_ = 0;
};

}  // namespace pk
