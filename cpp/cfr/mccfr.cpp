#include "cfr/mccfr.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>

#ifdef __linux__
#include <sys/mman.h>
#endif

namespace pk {
namespace {

constexpr int kMaxActions = 16;
constexpr uint64_t kBatchSize = 2048;  // multiple of 4, so 4-pass duplicate dealing aligns
constexpr int kMaxPending = 4096;
constexpr size_t kMaxPreBufEntries = 524288;  // ~8.4 MB/thread cap for thread-local preflop buffer
constexpr uint64_t kPreflopFlushEvery = 16384;

inline int64_t fast_llround(double x) {
  return static_cast<int64_t>(x >= 0.0 ? x + 0.5 : x - 0.5);
}

inline uint64_t fast_ullround(double x) {
  return static_cast<uint64_t>(x + 0.5);
}

template <typename Vec>
void alloc_zeroed(Vec& v, size_t n) {
  v.assign(n, typename Vec::value_type{});
}

}  // namespace

MccfrTrainer::MccfrTrainer(const BettingTree& tree, const Dealer& dealer, MccfrConfig cfg)
    : tree_(tree), dealer_(dealer), fast_ca_(dealer.fast_abstraction()), cfg_(cfg) {
  if (cfg_.threads < 1) throw std::invalid_argument("threads must be >= 1");

  for (int s = 0; s < 4; ++s) num_buckets_[s] = dealer_.num_buckets(s);

  const size_t n_nodes = tree_.num_nodes();
  for (auto& sa : street_actions_) sa.fill(0);

  struct BuildTmp {
    uint32_t first_child = 0;
    uint32_t local_offset = 0;
    uint32_t meta = 0;
    uint16_t fold_contrib = 0;
    uint16_t call_contrib = 0;
    uint16_t pot = 200;
    uint8_t nt_shift = 0;
  };
  std::vector<BuildTmp> tmp(n_nodes);
  tree_to_compact_.assign(n_nodes, UINT32_MAX);
  uint32_t dec_count = 0;
  bool compact_ok = (n_nodes > 0 && tree_.node(tree_.root()).player != -1);

  for (uint32_t n = 0; n < n_nodes; ++n) {
    const Node& src = tree_.node(n);
    BuildTmp& dst = tmp[n];
    const uint32_t p_code = src.player == -1 ? 2u : static_cast<uint32_t>(src.player);
    uint32_t flags = (src.fold_terminal ? 1u : 0u) | (src.folder == 1 ? 2u : 0u);
    if (src.player == -1) {
      dst.first_child = static_cast<uint32_t>(src.contrib[0]);
      dst.local_offset = static_cast<uint32_t>(src.contrib[1]);
      dst.meta = (p_code << 28) | (static_cast<uint32_t>(src.street) << 26) | (flags << 16);
      continue;
    }
    if (src.num_actions > kMaxActions) throw std::invalid_argument("node has too many actions");
    tree_to_compact_[n] = dec_count++;
    dst.first_child = src.first_child;
    dst.local_offset = static_cast<uint32_t>(street_actions_[src.street][src.player]);
    street_actions_[src.street][src.player] += src.num_actions;

    uint16_t nt_mask = 0;
    for (int a = 0; a < src.num_actions; ++a) {
      const Node& ch = tree_.node(src.first_child + a);
      if (ch.player != -1) nt_mask |= static_cast<uint16_t>(1u << a);
    }
    if (src.num_actions > 0) {
      const Node& c0 = tree_.node(src.first_child);
      if (c0.player == -1 && c0.fold_terminal && c0.folder == src.player &&
          c0.contrib[src.player] >= 0 && c0.contrib[src.player] <= 65535) {
        dst.fold_contrib = static_cast<uint16_t>(c0.contrib[src.player]);
        flags |= 4u;
      } else if (c0.player == -1 && !c0.fold_terminal && c0.contrib[0] == c0.contrib[1] &&
                 c0.contrib[0] >= 0 && c0.contrib[0] <= 65535) {
        dst.call_contrib = static_cast<uint16_t>(c0.contrib[0]);
        flags |= 8u;
      }
    }
    if (src.num_actions > 1) {
      const Node& c1 = tree_.node(src.first_child + 1);
      if (c1.player == -1 && !c1.fold_terminal && c1.contrib[0] == c1.contrib[1] &&
          c1.contrib[0] >= 0 && c1.contrib[0] <= 65535) {
        dst.call_contrib = static_cast<uint16_t>(c1.contrib[0]);
        flags |= 16u;
      }
    }
    const int64_t raw_pot = static_cast<int64_t>(src.contrib[0]) + static_cast<int64_t>(src.contrib[1]);
    if (raw_pot < 0 || raw_pot > 65535) compact_ok = false;
    dst.pot = static_cast<uint16_t>(std::clamp<int64_t>(raw_pot, 200, 65535));
    const uint32_t nts = (((flags & 12u) != 0) ? 1u : 0u) + (((flags & 16u) != 0) ? 1u : 0u);
    dst.nt_shift = static_cast<uint8_t>(nts);
    for (int a = 0; a < src.num_actions; ++a) {
      const bool is_nt = (nt_mask & (1u << a)) != 0;
      if (a < static_cast<int>(nts) ? is_nt : !is_nt) compact_ok = false;
    }
    dst.meta = (p_code << 28) | (static_cast<uint32_t>(src.street) << 26) |
               (static_cast<uint32_t>(src.num_actions) << 21) | (flags << 16) | nt_mask;
  }

  if (dec_count > 0xFFFFFFu) compact_ok = false;
  for (int s = 0; s < 4; ++s)
    for (int p = 0; p < 2; ++p)
      if (street_actions_[s][p] > 0xFFFFFFu) compact_ok = false;

  if (compact_ok) {
    for (uint32_t n = 0; n < n_nodes; ++n) {
      const Node& src = tree_.node(n);
      if (src.player == -1) continue;
      const uint32_t nts = tmp[n].nt_shift;
      if (nts < src.num_actions) {
        const uint32_t c_fc = tree_to_compact_[src.first_child + nts];
        for (int a = static_cast<int>(nts); a < src.num_actions; ++a) {
          if (tree_to_compact_[src.first_child + a] != c_fc + static_cast<uint32_t>(a - nts)) {
            compact_ok = false;
            break;
          }
        }
        if (!compact_ok) break;
      }
    }
  }

  compact_tree_ = compact_ok;
  if (compact_tree_) {
    root_node_ = tree_to_compact_[tree_.root()];
    nodes_.resize(dec_count);
    for (uint32_t n = 0; n < n_nodes; ++n) {
      const Node& src = tree_.node(n);
      if (src.player == -1) continue;
      const BuildTmp& bt = tmp[n];
      const uint32_t cn = tree_to_compact_[n];
      const uint32_t c_fc = (bt.nt_shift < src.num_actions)
                                ? tree_to_compact_[src.first_child + bt.nt_shift]
                                : 0u;
      TrainNode& dst = nodes_[cn];
      dst.fc_lo_pot = static_cast<uint64_t>(c_fc) |
                      (static_cast<uint64_t>(bt.local_offset) << 24) |
                      (static_cast<uint64_t>(bt.pot) << 48);
      dst.meta = bt.meta | (static_cast<uint32_t>(bt.nt_shift) << 30);
      dst.fold_contrib = bt.fold_contrib;
      dst.call_contrib = bt.call_contrib;
    }
  } else {
    tree_to_compact_.clear();
    root_node_ = tree_.root();
    nodes_.resize(n_nodes);
    for (uint32_t n = 0; n < n_nodes; ++n) {
      const BuildTmp& bt = tmp[n];
      TrainNode& dst = nodes_[n];
      dst.fc_lo_pot = static_cast<uint64_t>(bt.first_child) |
                      (static_cast<uint64_t>(bt.local_offset) << 32);
      dst.meta = bt.meta;
      dst.fold_contrib = bt.fold_contrib;
      dst.call_contrib = bt.call_contrib;
    }
  }

  size_t off = 0;
  for (int s = 0; s < 4; ++s) {
    for (int p = 0; p < 2; ++p) {
      street_base_[s][p] = off;
      off += static_cast<size_t>(num_buckets_[s]) * street_actions_[s][p];
    }
  }
  preflop_count_ = street_base_[1][0];
  hi_count_ = street_base_[2][0];
  lo_count_ = off - hi_count_;
  total_ia_ = off;

  alloc_zeroed(hi_regrets_, hi_count_);
  alloc_zeroed(lo_regrets_, lo_count_);
  alloc_zeroed(hi_sums_, hi_count_);
  alloc_zeroed(lo_sums_, lo_count_);

  std::seed_seq seq{cfg_.seed};
  std::vector<uint64_t> seeds(cfg_.threads);
  seq.generate(seeds.begin(), seeds.end());
  for (uint64_t s : seeds) {
    rngs_.emplace_back(s);
    legacy_rngs_.emplace_back(s);
  }

  use_pre_buf_ = (cfg_.threads > 1 && preflop_count_ > 0 && preflop_count_ <= kMaxPreBufEntries);
  if (use_pre_buf_) {
    pre_bufs_.resize(cfg_.threads);
    for (int t = 0; t < cfg_.threads; ++t) pre_bufs_[t].init(preflop_count_);
  }

  use_node_prune_thresh_ = false;
  for (int s = 0; s < 4; ++s) {
    const int64_t scale = (s <= 1) ? kHiRegretScale : kLoRegretScale;
    if (!std::isnan(cfg_.prune_pot_scales[s])) {
      use_node_prune_thresh_ = true;
      if (cfg_.prune_pot_scales[s] <= 0.0f) {
        use_pot_prune_[s] = false;
        prune_pot_mul_256_[s] = 0;
        prune_thresh_raw_[s] = std::numeric_limits<int64_t>::min();
      } else {
        use_pot_prune_[s] = true;
        prune_pot_mul_256_[s] = std::llround(
            static_cast<double>(cfg_.prune_pot_scales[s]) * 256.0 * static_cast<double>(scale));
        // Least-negative threshold on this street (200-chip min pot) protects all pruned regrets in discount().
        prune_thresh_raw_[s] = -static_cast<int64_t>(
            std::llround(static_cast<double>(cfg_.prune_pot_scales[s]) * 200.0 * static_cast<double>(scale)));
      }
    } else {
      use_pot_prune_[s] = false;
      prune_pot_mul_256_[s] = 0;
      const float thr = std::isnan(cfg_.prune_thresholds[s]) ? cfg_.prune_threshold : cfg_.prune_thresholds[s];
      prune_thresh_raw_[s] = static_cast<int64_t>(static_cast<double>(thr) * static_cast<double>(scale));
    }
  }
  if (use_node_prune_thresh_) {
    if (!compact_tree_) node_prune_thresh_.assign(n_nodes, std::numeric_limits<int64_t>::min());
    for (int s = 0; s < 4; ++s)
      for (int p = 0; p < 2; ++p)
        local_prune_thresh_[s][p].assign(street_actions_[s][p], std::numeric_limits<int64_t>::min());
    for (uint32_t n = 0; n < n_nodes; ++n) {
      const Node& src = tree_.node(n);
      if (src.player == -1) continue;
      const int s = src.street;
      int64_t thr = std::numeric_limits<int64_t>::min();
      if (std::isnan(cfg_.prune_pot_scales[s])) {
        thr = prune_thresh_raw_[s];
      } else if (cfg_.prune_pot_scales[s] > 0.0f) {
        const int64_t scale = (s <= 1) ? kHiRegretScale : kLoRegretScale;
        const int64_t pot = std::max<int64_t>(
            200, static_cast<int64_t>(src.contrib[0]) + static_cast<int64_t>(src.contrib[1]));
        thr = -static_cast<int64_t>(
            std::llround(static_cast<double>(cfg_.prune_pot_scales[s]) * static_cast<double>(pot) *
                         static_cast<double>(scale)));
      }
      if (!compact_tree_) node_prune_thresh_[n] = thr;
      auto& lvec = local_prune_thresh_[s][src.player];
      const uint32_t loff = compact_tree_ ? nodes_[tree_to_compact_[n]].local_offset<true>()
                                          : nodes_[n].local_offset<false>();
      for (int a = 0; a < src.num_actions; ++a) lvec[loff + a] = thr;
    }
  }

  if (cfg_.threads > 1) start_pool();
}

MccfrTrainer::~MccfrTrainer() { stop_pool(); }

void MccfrTrainer::start_pool() {
  pool_.reserve(cfg_.threads);
  for (int t = 0; t < cfg_.threads; ++t)
    pool_.emplace_back(&MccfrTrainer::worker_body, this, t);
}

void MccfrTrainer::stop_pool() {
  if (pool_.empty()) return;
  {
    std::lock_guard<std::mutex> lk(pool_mu_);
    job_kind_ = 3;
    ++job_gen_;
  }
  pool_cv_.notify_all();
  for (auto& th : pool_) th.join();
  pool_.clear();
}

size_t MccfrTrainer::infoset_index(uint32_t node, uint16_t bucket) const {
  const uint32_t cn = compact_tree_ ? tree_to_compact_[node] : node;
  const TrainNode& tn = nodes_[cn];
  const int s = tn.street();
  const int p = tn.player();
  const uint32_t loff = compact_tree_ ? tn.local_offset<true>() : tn.local_offset<false>();
  return street_base_[s][p] + static_cast<size_t>(bucket) * street_actions_[s][p] + loff;
}

double MccfrTrainer::get_regret_chips(size_t global_idx) const {
  if (global_idx < hi_count_)
    return static_cast<double>(hi_regrets_[global_idx]) / static_cast<double>(kHiRegretScale);
  return static_cast<double>(lo_regrets_[global_idx - hi_count_]) / static_cast<double>(kLoRegretScale);
}

void MccfrTrainer::set_regret_chips(size_t global_idx, double chips) {
  if (global_idx < hi_count_) {
    hi_regrets_[global_idx] = static_cast<int64_t>(std::llround(chips * kHiRegretScale));
  } else {
    const double scaled = std::clamp(chips * kLoRegretScale,
                                     static_cast<double>(kLoRegretFloor),
                                     static_cast<double>(kLoRegretCeil));
    lo_regrets_[global_idx - hi_count_] = static_cast<int32_t>(std::llround(scaled));
  }
}

double MccfrTrainer::get_strategy_sum(size_t global_idx) const {
  if (global_idx < hi_count_)
    return static_cast<double>(hi_sums_[global_idx]) *
           std::ldexp(1.0, static_cast<int>(hi_sum_shift_)) / kSumScale;
  return static_cast<double>(lo_sums_[global_idx - hi_count_]) *
         std::ldexp(1.0, static_cast<int>(lo_sum_shift_)) / kLoSumScale;
}

void MccfrTrainer::set_strategy_sum(size_t global_idx, double val) {
  if (global_idx < hi_count_) {
    if (val <= 0.0 || !std::isfinite(val)) {
      hi_sums_[global_idx] = 0;
    } else {
      double scaled = val * kSumScale * std::ldexp(1.0, -static_cast<int>(hi_sum_shift_));
      while (scaled >= static_cast<double>(kHiSumRescaleThreshold) && hi_sum_shift_ < 60) {
        for (uint64_t& x : hi_sums_) x >>= 1;
        ++hi_sum_shift_;
        scaled *= 0.5;
      }
      hi_sums_[global_idx] = static_cast<uint64_t>(
          std::min<double>(std::round(scaled), static_cast<double>(UINT64_MAX)));
    }
    return;
  }
  const size_t lo_i = global_idx - hi_count_;
  if (val <= 0.0 || !std::isfinite(val)) {
    lo_sums_[lo_i] = 0;
    return;
  }
  double scaled = val * kLoSumScale * std::ldexp(1.0, -static_cast<int>(lo_sum_shift_));
  while (scaled >= static_cast<double>(kLoSumRescaleThreshold) && lo_sum_shift_ < 60) {
    for (uint32_t& x : lo_sums_) x >>= 1;
    ++lo_sum_shift_;
    scaled *= 0.5;
  }
  lo_sums_[lo_i] = static_cast<uint32_t>(std::min<double>(std::round(scaled), static_cast<double>(UINT32_MAX)));
}

template <bool MultiThreaded>
inline void MccfrTrainer::add_regret_raw(size_t idx, int64_t delta, bool is_hi,
                                         PreflopLocalBuf* pre_buf) {
  if (delta == 0) return;
  if (is_hi) {
    if constexpr (MultiThreaded) {
      if (pre_buf && idx < preflop_count_) {
        pre_buf->reg[idx] += delta;
        if (!pre_buf->mark_reg[idx]) {
          pre_buf->mark_reg[idx] = 1;
          pre_buf->dirty_reg.push_back(static_cast<uint32_t>(idx));
        }
        return;
      }
      // Hogwild relaxed RMW (zero LOCK prefix; collision rate on flop is negligible).
      std::atomic_ref<int64_t> ref(hi_regrets_[idx]);
      ref.store(ref.load(std::memory_order_relaxed) + delta, std::memory_order_relaxed);
    } else {
      hi_regrets_[idx] += delta;
    }
    return;
  }
  const size_t lo_i = idx - hi_count_;
  const int32_t d32 = static_cast<int32_t>(
      std::clamp<int64_t>(delta, -500'000'000, 500'000'000));
  if constexpr (MultiThreaded) {
    // Hogwild relaxed RMW (zero LOCK prefix; 1-in-10M collision rate on turn/river).
    std::atomic_ref<int32_t> ref(lo_regrets_[lo_i]);
    const int64_t next = static_cast<int64_t>(ref.load(std::memory_order_relaxed)) + d32;
    ref.store(static_cast<int32_t>(std::clamp<int64_t>(next, kLoRegretFloor, kLoRegretCeil)),
              std::memory_order_relaxed);
  } else {
    const int64_t next = static_cast<int64_t>(lo_regrets_[lo_i]) + d32;
    lo_regrets_[lo_i] = static_cast<int32_t>(
        std::clamp<int64_t>(next, kLoRegretFloor, kLoRegretCeil));
  }
}

template <bool MultiThreaded>
inline void MccfrTrainer::add_hi_sum_raw(size_t idx, uint64_t delta, bool is_preflop,
                                         PreflopLocalBuf* pre_buf) {
  if (delta == 0) return;
  if constexpr (MultiThreaded) {
    if (pre_buf && is_preflop) {
      const uint64_t cur = pre_buf->sum[idx];
      const uint64_t next = (cur > UINT64_MAX - delta) ? UINT64_MAX : cur + delta;
      pre_buf->sum[idx] = next;
      if (next >= kHiSumRescaleThreshold) [[unlikely]]
        hi_sum_needs_rescale_.store(true, std::memory_order_relaxed);
      if (!pre_buf->mark_sum[idx]) {
        pre_buf->mark_sum[idx] = 1;
        pre_buf->dirty_sum.push_back(static_cast<uint32_t>(idx));
      }
      return;
    }
    std::atomic_ref<uint64_t> ref(hi_sums_[idx]);
    const uint64_t cur = ref.load(std::memory_order_relaxed);
    const uint64_t next = (cur > UINT64_MAX - delta) ? UINT64_MAX : cur + delta;
    ref.store(next, std::memory_order_relaxed);
    if (next >= kHiSumRescaleThreshold) [[unlikely]]
      hi_sum_needs_rescale_.store(true, std::memory_order_relaxed);
  } else {
    const uint64_t cur = hi_sums_[idx];
    const uint64_t next = (cur > UINT64_MAX - delta) ? UINT64_MAX : cur + delta;
    hi_sums_[idx] = next;
    if (next >= kHiSumRescaleThreshold) [[unlikely]]
      hi_sum_needs_rescale_.store(true, std::memory_order_relaxed);
  }
}

template <bool MultiThreaded>
inline void MccfrTrainer::add_lo_sum_raw(size_t idx, uint32_t delta) {
  if (delta == 0) return;
  const size_t lo_i = idx - hi_count_;
  uint32_t next;
  if constexpr (MultiThreaded) {
    std::atomic_ref<uint32_t> ref(lo_sums_[lo_i]);
    const uint64_t sum = static_cast<uint64_t>(ref.load(std::memory_order_relaxed)) + delta;
    next = sum > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(sum);
    ref.store(next, std::memory_order_relaxed);
  } else {
    const uint64_t sum = static_cast<uint64_t>(lo_sums_[lo_i]) + delta;
    next = sum > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(sum);
    lo_sums_[lo_i] = next;
  }
  if (next >= kLoSumRescaleThreshold) [[unlikely]]
    lo_sum_needs_rescale_.store(true, std::memory_order_relaxed);
}

template <bool MultiThreaded>
void MccfrTrainer::flush_preflop(PreflopLocalBuf& buf) {
  for (uint32_t idx : buf.dirty_reg) {
    const int64_t d = buf.reg[idx];
    buf.reg[idx] = 0;
    buf.mark_reg[idx] = 0;
    if (d != 0)
      std::atomic_ref<int64_t>(hi_regrets_[idx]).fetch_add(d, std::memory_order_relaxed);
  }
  buf.dirty_reg.clear();
  for (uint32_t idx : buf.dirty_sum) {
    const uint64_t d = buf.sum[idx];
    buf.sum[idx] = 0;
    buf.mark_sum[idx] = 0;
    if (d != 0) {
      const uint64_t prev =
          std::atomic_ref<uint64_t>(hi_sums_[idx]).fetch_add(d, std::memory_order_relaxed);
      if (prev >= kHiSumRescaleThreshold || prev > UINT64_MAX - d ||
          prev + d >= kHiSumRescaleThreshold) [[unlikely]]
        hi_sum_needs_rescale_.store(true, std::memory_order_relaxed);
    }
  }
  buf.dirty_sum.clear();
}

std::vector<float> MccfrTrainer::current_strategy(uint32_t node, uint16_t bucket) const {
  if (hi_regrets_.size() != hi_count_ || lo_regrets_.size() != lo_count_)
    throw std::logic_error("regrets were released");
  const uint32_t cn = compact_tree_ ? tree_to_compact_[node] : node;
  const TrainNode& tn = nodes_[cn];
  const int na = tn.num_actions();
  const bool is_hi = tn.street() <= 1;
  const size_t base = infoset_index(node, bucket);
  double w[kMaxActions];
  double sum = 0.0;
  for (int a = 0; a < na; ++a) {
    const int64_t r = is_hi ? hi_regrets_[base + a] : lo_regrets_[base + a - hi_count_];
    w[a] = r > 0 ? static_cast<double>(r) : 0.0;
    sum += w[a];
  }
  std::vector<float> out(na);
  if (sum > 0.0) {
    const double inv = 1.0 / sum;
    for (int a = 0; a < na; ++a) out[a] = static_cast<float>(w[a] * inv);
  } else {
    const float u = 1.0f / static_cast<float>(na);
    for (int a = 0; a < na; ++a) out[a] = u;
  }
  return out;
}

void MccfrTrainer::average_strategy_into(uint32_t node, uint16_t bucket, float* out) const {
  const uint32_t cn = compact_tree_ ? tree_to_compact_[node] : node;
  const TrainNode& tn = nodes_[cn];
  const int na = tn.num_actions();
  const size_t base = infoset_index(node, bucket);
  double sum = 0.0;
  if (tn.street() <= 1) {
    for (int a = 0; a < na; ++a) sum += static_cast<double>(hi_sums_[base + a]);
    if (sum > 0.0) {
      const double inv = 1.0 / sum;
      for (int a = 0; a < na; ++a)
        out[a] = static_cast<float>(static_cast<double>(hi_sums_[base + a]) * inv);
      return;
    }
  } else {
    const size_t lo_base = base - hi_count_;
    for (int a = 0; a < na; ++a) sum += static_cast<double>(lo_sums_[lo_base + a]);
    if (sum > 0.0) {
      const double inv = 1.0 / sum;
      for (int a = 0; a < na; ++a)
        out[a] = static_cast<float>(static_cast<double>(lo_sums_[lo_base + a]) * inv);
      return;
    }
  }
  const float u = 1.0f / static_cast<float>(na);
  for (int a = 0; a < na; ++a) out[a] = u;
}

std::vector<float> MccfrTrainer::average_strategy(uint32_t node, uint16_t bucket) const {
  const uint32_t cn = compact_tree_ ? tree_to_compact_[node] : node;
  std::vector<float> out(nodes_[cn].num_actions());
  average_strategy_into(node, bucket, out.data());
  return out;
}

template <bool MultiThreaded>
[[gnu::noinline]] void MccfrTrainer::update_hi_strategy(size_t base, bool is_preflop, int na,
                                                        const int64_t* pos, int64_t pos_sum,
                                                        int pos_count, int last_pos, double sw_hi,
                                                        PreflopLocalBuf* pre_buf) {
  if (sw_hi >= 1e15) [[unlikely]] hi_sum_needs_rescale_.store(true, std::memory_order_relaxed);
  if (pos_count == 1) {
    const uint64_t d = std::min<uint64_t>(fast_ullround(sw_hi), uint64_t{1} << 60);
    add_hi_sum_raw<MultiThreaded>(base + last_pos, d, is_preflop, pre_buf);
  } else if (pos_sum > 0) {
    const double inv = 1.0 / static_cast<double>(pos_sum);
    for (int a = 0; a < na; ++a) {
      if (pos[a] > 0) {
        const uint64_t d =
            std::min<uint64_t>(fast_ullround(static_cast<double>(pos[a]) * inv * sw_hi),
                               uint64_t{1} << 60);
        add_hi_sum_raw<MultiThreaded>(base + a, d, is_preflop, pre_buf);
      }
    }
  } else {
    const uint64_t d =
        std::min<uint64_t>(fast_ullround(sw_hi / static_cast<double>(na)), uint64_t{1} << 60);
    for (int a = 0; a < na; ++a) add_hi_sum_raw<MultiThreaded>(base + a, d, is_preflop, pre_buf);
  }
}

template <bool MultiThreaded>
[[gnu::noinline]] void MccfrTrainer::update_lo_strategy(size_t base, int na, const int32_t* pos,
                                                        int64_t pos_sum, int pos_count,
                                                        int last_pos, double sw_lo) {
  if (sw_lo >= 1e8) [[unlikely]] lo_sum_needs_rescale_.store(true, std::memory_order_relaxed);
  if (pos_count == 1) {
    const uint32_t d = static_cast<uint32_t>(std::min<uint64_t>(fast_ullround(sw_lo), 0x3FFFFFFFu));
    add_lo_sum_raw<MultiThreaded>(base + last_pos, d);
  } else if (pos_sum > 0) {
    const double inv = 1.0 / static_cast<double>(pos_sum);
    for (int a = 0; a < na; ++a) {
      if (pos[a] > 0) {
        const uint64_t d64 = fast_ullround(static_cast<double>(pos[a]) * inv * sw_lo);
        add_lo_sum_raw<MultiThreaded>(
            base + a, static_cast<uint32_t>(std::min<uint64_t>(d64, 0x3FFFFFFFu)));
      }
    }
  } else {
    const uint32_t d = static_cast<uint32_t>(
        std::min<uint64_t>(fast_ullround(sw_lo / static_cast<double>(na)), 0x3FFFFFFFu));
    for (int a = 0; a < na; ++a) add_lo_sum_raw<MultiThreaded>(base + a, d);
  }
}

template <bool MultiThreaded, bool BufferRegrets, bool Lazy, bool Compact>
float MccfrTrainer::traverse_lo(uint32_t n, TraverseCtx& ctx) {
  const int traverser = ctx.traverser;
  const TrainNode& tn = nodes_[n];
  const uint32_t flags = tn.flags();
  if constexpr (!Compact) {
    const int p_chk = tn.player();
    if (p_chk == -1) {
      const int opp = 1 - traverser;
      if (flags & 1u) {
        const int folder = (flags & 2u) ? 1 : 0;
        return static_cast<float>(folder == traverser ? -tn.term_contrib(traverser)
                                                      : tn.term_contrib(opp));
      }
      const int8_t sd = Lazy ? static_cast<const LazyDeal*>(ctx.deal_ptr)->get_showdown()
                             : static_cast<const Deal*>(ctx.deal_ptr)->showdown;
      if (sd == 0) return 0.0f;
      const bool win = (sd == 1) == (traverser == 0);
      return static_cast<float>(win ? tn.term_contrib(opp) : -tn.term_contrib(traverser));
    }
  }

  const int p = tn.player();
  const int s = tn.street();
  size_t b_base = ctx.ptrs.base[p][s];
  if (b_base == SIZE_MAX) {
    const uint16_t b = Lazy ? static_cast<const LazyDeal*>(ctx.deal_ptr)->get_bucket(p, s)
                            : static_cast<const Deal*>(ctx.deal_ptr)->bucket[p][s];
    b_base = street_base_[s][p] + static_cast<size_t>(b) * street_actions_[s][p];
    ctx.ptrs.base[p][s] = b_base;
  }
  const size_t base = b_base + tn.local_offset<Compact>();
  const int na = tn.num_actions();

  int32_t r_raw[kMaxActions];
  int32_t pos[kMaxActions];
  int64_t pos_sum = 0;
  int pos_count = 0;
  int last_pos = 0;

  int32_t* lo_ptr = lo_regrets_.data() + (base - hi_count_);
  for (int a = 0; a < na; ++a) {
    const int32_t r = MultiThreaded
                          ? std::atomic_ref<int32_t>(lo_ptr[a]).load(std::memory_order_relaxed)
                          : lo_ptr[a];
    r_raw[a] = r;
    const bool is_pos = r > 0;
    const int32_t pr = is_pos ? r : 0;
    pos[a] = pr;
    pos_sum += pr;
    pos_count += is_pos;
    last_pos = is_pos ? a : last_pos;
  }

  auto eval_showdown_shortcut = [&](uint16_t call_c) -> float {
    const int8_t sd = Lazy ? static_cast<const LazyDeal*>(ctx.deal_ptr)->get_showdown()
                           : static_cast<const Deal*>(ctx.deal_ptr)->showdown;
    if (sd == 0) return 0.0f;
    const bool win = (sd == 1) == (traverser == 0);
    return win ? static_cast<float>(call_c) : -static_cast<float>(call_c);
  };

  const uint32_t fc = tn.first_child<Compact>();
  const uint32_t nts = Compact ? tn.nt_shift() : 0u;

  if (p == traverser) {
    float util[kMaxActions];
    uint16_t explored_mask = 0;
    float node_util = 0.0f;
    const int64_t prune_thresh =
        Compact ? (use_pot_prune_[s]
                       ? -((static_cast<int64_t>(tn.pot()) * prune_pot_mul_256_[s] + 128) >> 8)
                       : prune_thresh_raw_[s])
                : (use_node_prune_thresh_ ? node_prune_thresh_[n] : prune_thresh_raw_[s]);
    const uint16_t nt_mask = Compact ? 0u : tn.non_terminal_mask();
    const bool pure = (pos_count == 1);
    const float inv_sum =
        pure ? 1.0f : (pos_sum > 0 ? 1.0f / static_cast<float>(pos_sum) : 1.0f / static_cast<float>(na));

    for (int a = 0; a < na; ++a) {
      const float prob = pure ? (a == last_pos ? 1.0f : 0.0f)
                              : (pos_sum > 0 ? static_cast<float>(pos[a]) * inv_sum : inv_sum);
      const bool is_nt = Compact ? (a >= static_cast<int>(nts)) : ((nt_mask & (1u << a)) != 0);
      if (ctx.prune && prob == 0.0f && is_nt && static_cast<int64_t>(r_raw[a]) < prune_thresh)
        continue;
      explored_mask |= static_cast<uint16_t>(1u << a);
      if (a == 0 && (flags & 4u)) {
        util[0] = -static_cast<float>(tn.fold_contrib);
      } else if ((a == 0 && (flags & 8u)) || (a == 1 && (flags & 16u))) {
        util[a] = eval_showdown_shortcut(tn.call_contrib);
      } else {
        const uint32_t ch = Compact ? (fc + static_cast<uint32_t>(a) - nts) : (fc + a);
        util[a] = traverse_lo<MultiThreaded, BufferRegrets, Lazy, Compact>(ch, ctx);
      }
      if (!pure) node_util += prob * util[a];
    }
    if (pure) node_util = util[last_pos];

    if (!pure || explored_mask != static_cast<uint16_t>(1u << last_pos)) {
      for (int a = 0; a < na; ++a) {
        if (!(explored_mask & (1u << a))) continue;
        if (pure && a == last_pos) continue;
        const int64_t delta = static_cast<int64_t>(std::lrintf(util[a] - node_util));
        if (delta == 0) continue;
        if ((delta < 0 && r_raw[a] <= kLoRegretFloor) ||
            (delta > 0 && r_raw[a] >= kLoRegretCeil))
          continue;
        const size_t idx = base + a;
        if constexpr (BufferRegrets) {
          if (ctx.n_pending < kMaxPending && idx <= UINT32_MAX && delta >= INT32_MIN &&
              delta <= INT32_MAX) {
            ctx.pending[ctx.n_pending++] = {static_cast<uint32_t>(idx), static_cast<int32_t>(delta)};
          } else {
            add_regret_raw<MultiThreaded>(idx, delta, false, nullptr);
          }
        } else {
          add_regret_raw<MultiThreaded>(idx, delta, false, nullptr);
        }
      }
    }
    return node_util;
  }

  if (ctx.update_strategy) [[unlikely]]
    update_lo_strategy<MultiThreaded>(base, na, pos, pos_sum, pos_count, last_pos, ctx.sw_lo);

  int pick;
  if (pos_count == 1) {
    pick = last_pos;
  } else if (pos_sum > 0) {
    pick = na - 1;
    int64_t r = static_cast<int64_t>(ctx.rng->uniform_u64(static_cast<uint64_t>(pos_sum)));
    for (int a = 0; a < na; ++a) {
      if ((r -= pos[a]) < 0) {
        pick = a;
        break;
      }
    }
  } else {
    pick = static_cast<int>(ctx.rng->uniform_u32(static_cast<uint32_t>(na)));
  }

  if (pick == 0 && (flags & 4u)) return static_cast<float>(tn.fold_contrib);
  if ((pick == 0 && (flags & 8u)) || (pick == 1 && (flags & 16u)))
    return eval_showdown_shortcut(tn.call_contrib);
  const uint32_t ch = Compact ? (fc + static_cast<uint32_t>(pick) - nts) : (fc + pick);
  return traverse_lo<MultiThreaded, BufferRegrets, Lazy, Compact>(ch, ctx);
}

template <bool MultiThreaded, bool BufferRegrets, bool Lazy, bool Compact>
float MccfrTrainer::traverse_hi(uint32_t n, TraverseCtx& ctx) {
  const int traverser = ctx.traverser;
  const TrainNode& tn = nodes_[n];
  const uint32_t flags = tn.flags();
  if constexpr (!Compact) {
    const int p_chk = tn.player();
    if (p_chk == -1) {
      const int opp = 1 - traverser;
      if (flags & 1u) {
        const int folder = (flags & 2u) ? 1 : 0;
        return static_cast<float>(folder == traverser ? -tn.term_contrib(traverser)
                                                      : tn.term_contrib(opp));
      }
      const int8_t sd = Lazy ? static_cast<const LazyDeal*>(ctx.deal_ptr)->get_showdown()
                             : static_cast<const Deal*>(ctx.deal_ptr)->showdown;
      if (sd == 0) return 0.0f;
      const bool win = (sd == 1) == (traverser == 0);
      return static_cast<float>(win ? tn.term_contrib(opp) : -tn.term_contrib(traverser));
    }
  }

  const int p = tn.player();
  const int s = tn.street();
  size_t b_base = ctx.ptrs.base[p][s];
  if (b_base == SIZE_MAX) {
    const uint16_t b = Lazy ? static_cast<const LazyDeal*>(ctx.deal_ptr)->get_bucket(p, s)
                            : static_cast<const Deal*>(ctx.deal_ptr)->bucket[p][s];
    b_base = street_base_[s][p] + static_cast<size_t>(b) * street_actions_[s][p];
    ctx.ptrs.base[p][s] = b_base;
  }
  const size_t base = b_base + tn.local_offset<Compact>();
  const int na = tn.num_actions();

  int64_t r_raw[kMaxActions];
  int64_t pos[kMaxActions];
  int64_t pos_sum = 0;
  int pos_count = 0;
  int last_pos = 0;

  int64_t* hi_ptr = hi_regrets_.data() + base;
  if (MultiThreaded && ctx.pre_buf && s == 0) {
    const int64_t* buf_ptr = ctx.pre_buf->reg.data() + base;
    for (int a = 0; a < na; ++a) {
      const int64_t r =
          std::atomic_ref<int64_t>(hi_ptr[a]).load(std::memory_order_relaxed) + buf_ptr[a];
      r_raw[a] = r;
      const bool is_pos = r > 0;
      const int64_t pr = is_pos ? r : 0;
      pos[a] = pr;
      pos_sum += pr;
      pos_count += is_pos;
      last_pos = is_pos ? a : last_pos;
    }
  } else {
    for (int a = 0; a < na; ++a) {
      const int64_t r = MultiThreaded
                            ? std::atomic_ref<int64_t>(hi_ptr[a]).load(std::memory_order_relaxed)
                            : hi_ptr[a];
      r_raw[a] = r;
      const bool is_pos = r > 0;
      const int64_t pr = is_pos ? r : 0;
      pos[a] = pr;
      pos_sum += pr;
      pos_count += is_pos;
      last_pos = is_pos ? a : last_pos;
    }
  }

  auto eval_showdown_shortcut = [&](uint16_t call_c) -> float {
    const int8_t sd = Lazy ? static_cast<const LazyDeal*>(ctx.deal_ptr)->get_showdown()
                           : static_cast<const Deal*>(ctx.deal_ptr)->showdown;
    if (sd == 0) return 0.0f;
    const bool win = (sd == 1) == (traverser == 0);
    return win ? static_cast<float>(call_c) : -static_cast<float>(call_c);
  };

  const uint32_t fc = tn.first_child<Compact>();
  const uint32_t nts = Compact ? tn.nt_shift() : 0u;

  if (p == traverser) {
    float util[kMaxActions];
    uint16_t explored_mask = 0;
    float node_util = 0.0f;
    const int64_t prune_thresh =
        Compact ? (use_pot_prune_[s]
                       ? -((static_cast<int64_t>(tn.pot()) * prune_pot_mul_256_[s] + 128) >> 8)
                       : prune_thresh_raw_[s])
                : (use_node_prune_thresh_ ? node_prune_thresh_[n] : prune_thresh_raw_[s]);
    const uint16_t nt_mask = Compact ? 0u : tn.non_terminal_mask();
    const bool pure = (pos_count == 1);
    const float inv_sum =
        pure ? 1.0f : (pos_sum > 0 ? 1.0f / static_cast<float>(pos_sum) : 1.0f / static_cast<float>(na));

    for (int a = 0; a < na; ++a) {
      const float prob = pure ? (a == last_pos ? 1.0f : 0.0f)
                              : (pos_sum > 0 ? static_cast<float>(pos[a]) * inv_sum : inv_sum);
      const bool is_nt = Compact ? (a >= static_cast<int>(nts)) : ((nt_mask & (1u << a)) != 0);
      if (ctx.prune && prob == 0.0f && is_nt && r_raw[a] < prune_thresh) continue;
      explored_mask |= static_cast<uint16_t>(1u << a);
      if (a == 0 && (flags & 4u)) {
        util[0] = -static_cast<float>(tn.fold_contrib);
      } else if ((a == 0 && (flags & 8u)) || (a == 1 && (flags & 16u))) {
        util[a] = eval_showdown_shortcut(tn.call_contrib);
      } else {
        const uint32_t ch = Compact ? (fc + static_cast<uint32_t>(a) - nts) : (fc + a);
        if (nodes_[ch].street() >= 2) {
          util[a] = traverse_lo<MultiThreaded, BufferRegrets, Lazy, Compact>(ch, ctx);
        } else {
          util[a] = traverse_hi<MultiThreaded, BufferRegrets, Lazy, Compact>(ch, ctx);
        }
      }
      if (!pure) node_util += prob * util[a];
    }
    if (pure) node_util = util[last_pos];

    if (!pure || explored_mask != static_cast<uint16_t>(1u << last_pos)) {
      for (int a = 0; a < na; ++a) {
        if (!(explored_mask & (1u << a))) continue;
        if (pure && a == last_pos) continue;
        const int64_t delta = fast_llround(
            (static_cast<double>(util[a]) - static_cast<double>(node_util)) *
            static_cast<double>(kHiRegretScale));
        if (delta == 0) continue;
        const size_t idx = base + a;
        if constexpr (BufferRegrets) {
          if (ctx.n_pending < kMaxPending && idx <= UINT32_MAX && delta >= INT32_MIN &&
              delta <= INT32_MAX) {
            ctx.pending[ctx.n_pending++] = {static_cast<uint32_t>(idx), static_cast<int32_t>(delta)};
          } else {
            add_regret_raw<MultiThreaded>(idx, delta, true, ctx.pre_buf);
          }
        } else {
          add_regret_raw<MultiThreaded>(idx, delta, true, ctx.pre_buf);
        }
      }
    }
    return node_util;
  }

  if (ctx.update_strategy) [[unlikely]]
    update_hi_strategy<MultiThreaded>(base, s == 0, na, pos, pos_sum, pos_count, last_pos,
                                      ctx.sw_hi, ctx.pre_buf);

  int pick;
  if (pos_count == 1) {
    pick = last_pos;
  } else if (pos_sum > 0) {
    pick = na - 1;
    int64_t r = static_cast<int64_t>(ctx.rng->uniform_u64(static_cast<uint64_t>(pos_sum)));
    for (int a = 0; a < na; ++a) {
      if ((r -= pos[a]) < 0) {
        pick = a;
        break;
      }
    }
  } else {
    pick = static_cast<int>(ctx.rng->uniform_u32(static_cast<uint32_t>(na)));
  }

  if (pick == 0 && (flags & 4u)) return static_cast<float>(tn.fold_contrib);
  if ((pick == 0 && (flags & 8u)) || (pick == 1 && (flags & 16u)))
    return eval_showdown_shortcut(tn.call_contrib);
  const uint32_t ch = Compact ? (fc + static_cast<uint32_t>(pick) - nts) : (fc + pick);
  if (nodes_[ch].street() >= 2)
    return traverse_lo<MultiThreaded, BufferRegrets, Lazy, Compact>(ch, ctx);
  return traverse_hi<MultiThreaded, BufferRegrets, Lazy, Compact>(ch, ctx);
}

inline double MccfrTrainer::iter_strategy_weight(uint64_t i) const {
  if (cfg_.strategy_every > 1 && (((i >> 1) % cfg_.strategy_every) != 0)) return 0.0;
  double w = static_cast<double>(cfg_.strategy_every);
  if (cfg_.strategy_weight_gamma > 0.0) {
    const double t = 1.0 + static_cast<double>(i) /
                               static_cast<double>(std::max<uint64_t>(1, cfg_.strategy_weight_period));
    if (cfg_.strategy_weight_gamma == 1.0) w *= t;
    else if (cfg_.strategy_weight_gamma == 2.0) w *= (t * t);
    else w *= std::pow(t, cfg_.strategy_weight_gamma);
  }
  return w;
}

template <bool MultiThreaded, bool CheckStop, bool Compact>
uint64_t MccfrTrainer::run_fast_range(uint64_t b0, uint64_t b1, FastRng& rng,
                                      PreflopLocalBuf* pre_buf, PendingRegret* pending,
                                      uint64_t& since_flush) {
  const double hi_scale = kSumScale * std::ldexp(1.0, -static_cast<int>(hi_sum_shift_));
  const double lo_scale = kLoSumScale * std::ldexp(1.0, -static_cast<int>(lo_sum_shift_));
  const bool root_lo = (nodes_[root_node_].street() >= 2);

  auto run_one_pass = [&](auto buf_tag, uint64_t iter, const void* dp, TraverseCtx& ctx) {
    constexpr bool kBuf = decltype(buf_tag)::value;
    ctx.deal_ptr = dp;
    ctx.traverser = static_cast<int>(iter & 1u);
    ctx.prune = (iter >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
    const double sw = iter_strategy_weight(iter);
    ctx.update_strategy = (sw > 0.0);
    ctx.sw_hi = sw * hi_scale;
    ctx.sw_lo = sw * lo_scale;
    if (root_lo) traverse_lo<MultiThreaded, kBuf, true, Compact>(root_node_, ctx);
    else traverse_hi<MultiThreaded, kBuf, true, Compact>(root_node_, ctx);
  };

  auto init_ctx = [&](TraverseCtx& ctx) {
    for (int pp = 0; pp < 2; ++pp)
      for (int ss = 0; ss < 4; ++ss) ctx.ptrs.base[pp][ss] = SIZE_MAX;
    ctx.rng = &rng;
    ctx.pre_buf = pre_buf;
    ctx.pending = pending;
    ctx.n_pending = 0;
  };

  uint64_t i = b0;
  for (; i + 3 < b1; i += 4) {
    if constexpr (CheckStop) {
      if (stop_requested_.load(std::memory_order_relaxed)) return i;
    }
    Card cards[9];
    HunlDealer::deal_cards_fast(rng, cards);
    LazyDeal deal;
    deal.init(fast_ca_, cards);
    TraverseCtx ctx;
    init_ctx(ctx);
    run_one_pass(std::true_type{}, i, &deal, ctx);
    run_one_pass(std::false_type{}, i + 1, &deal, ctx);
    for (int k = 0; k < ctx.n_pending; ++k) {
      const size_t idx = pending[k].idx;
      add_regret_raw<MultiThreaded>(idx, pending[k].delta, idx < hi_count_, pre_buf);
    }

    // Seat-swapped duplicate deal on the same board: reuses all 6 bucket lookups + showdown.
    LazyDeal swapped_deal;
    swapped_deal.ca = deal.ca;
    swapped_deal.cards[0] = deal.cards[2];
    swapped_deal.cards[1] = deal.cards[3];
    swapped_deal.cards[2] = deal.cards[0];
    swapped_deal.cards[3] = deal.cards[1];
    std::memcpy(swapped_deal.cards + 4, deal.cards + 4, 5);
    TraverseCtx swapped_ctx;
    swapped_ctx.rng = &rng;
    swapped_ctx.pre_buf = pre_buf;
    swapped_ctx.pending = pending;
    swapped_ctx.n_pending = 0;
    for (int ss = 0; ss < 4; ++ss) {
      const uint16_t kb0 = deal.bucket[1][ss];
      const uint16_t kb1 = deal.bucket[0][ss];
      swapped_deal.bucket[0][ss] = kb0;
      swapped_deal.bucket[1][ss] = kb1;
      swapped_ctx.ptrs.base[0][ss] =
          kb0 == UINT16_MAX ? SIZE_MAX : street_base_[ss][0] + static_cast<size_t>(kb0) * street_actions_[ss][0];
      swapped_ctx.ptrs.base[1][ss] =
          kb1 == UINT16_MAX ? SIZE_MAX : street_base_[ss][1] + static_cast<size_t>(kb1) * street_actions_[ss][1];
    }
    swapped_deal.showdown =
        (deal.showdown == 2) ? int8_t{2} : static_cast<int8_t>(-deal.showdown);
    run_one_pass(std::true_type{}, i + 2, &swapped_deal, swapped_ctx);
    run_one_pass(std::false_type{}, i + 3, &swapped_deal, swapped_ctx);
    for (int k = 0; k < swapped_ctx.n_pending; ++k) {
      const size_t idx = pending[k].idx;
      add_regret_raw<MultiThreaded>(idx, pending[k].delta, idx < hi_count_, pre_buf);
    }

    if constexpr (MultiThreaded) {
      if (pre_buf && (since_flush += 4) >= kPreflopFlushEvery) {
        flush_preflop<true>(*pre_buf);
        since_flush = 0;
      }
    }
  }
  for (; i + 1 < b1; i += 2) {
    if constexpr (CheckStop) {
      if (stop_requested_.load(std::memory_order_relaxed)) return i;
    }
    Card cards[9];
    HunlDealer::deal_cards_fast(rng, cards);
    LazyDeal deal;
    deal.init(fast_ca_, cards);
    TraverseCtx ctx;
    init_ctx(ctx);
    run_one_pass(std::true_type{}, i, &deal, ctx);
    run_one_pass(std::false_type{}, i + 1, &deal, ctx);
    for (int k = 0; k < ctx.n_pending; ++k) {
      const size_t idx = pending[k].idx;
      add_regret_raw<MultiThreaded>(idx, pending[k].delta, idx < hi_count_, pre_buf);
    }
    if constexpr (MultiThreaded) {
      if (pre_buf && (since_flush += 2) >= kPreflopFlushEvery) {
        flush_preflop<true>(*pre_buf);
        since_flush = 0;
      }
    }
  }
  for (; i < b1; ++i) {
    if constexpr (CheckStop) {
      if (stop_requested_.load(std::memory_order_relaxed)) return i;
    }
    Card cards[9];
    HunlDealer::deal_cards_fast(rng, cards);
    LazyDeal deal;
    deal.init(fast_ca_, cards);
    TraverseCtx ctx;
    init_ctx(ctx);
    run_one_pass(std::false_type{}, i, &deal, ctx);
    if constexpr (MultiThreaded) {
      if (pre_buf && ++since_flush >= kPreflopFlushEvery) {
        flush_preflop<true>(*pre_buf);
        since_flush = 0;
      }
    }
  }
  return i;
}

template <bool MultiThreaded, bool CheckStop>
uint64_t MccfrTrainer::run_range(uint64_t b0, uint64_t b1, FastRng& rng, std::mt19937_64& lrng,
                                 PreflopLocalBuf* pre_buf, PendingRegret* pending,
                                 uint64_t& since_flush) {
  if (fast_ca_) {
    return compact_tree_
               ? run_fast_range<MultiThreaded, CheckStop, true>(b0, b1, rng, pre_buf, pending, since_flush)
               : run_fast_range<MultiThreaded, CheckStop, false>(b0, b1, rng, pre_buf, pending, since_flush);
  }
  const double hi_scale = kSumScale * std::ldexp(1.0, -static_cast<int>(hi_sum_shift_));
  const double lo_scale = kLoSumScale * std::ldexp(1.0, -static_cast<int>(lo_sum_shift_));
  const bool root_lo = (nodes_[root_node_].street() >= 2);
  uint64_t i = b0;
  for (; i < b1; ++i) {
    if constexpr (CheckStop) {
      if (stop_requested_.load(std::memory_order_relaxed)) break;
    }
    const Deal deal = dealer_.deal(lrng);
    TraverseCtx ctx;
    for (int pp = 0; pp < 2; ++pp)
      for (int ss = 0; ss < 4; ++ss) ctx.ptrs.base[pp][ss] = SIZE_MAX;
    ctx.deal_ptr = &deal;
    ctx.rng = &rng;
    ctx.pre_buf = pre_buf;
    ctx.pending = nullptr;
    ctx.n_pending = 0;
    ctx.traverser = static_cast<int>(i & 1u);
    ctx.prune = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
    const double sw = iter_strategy_weight(i);
    ctx.update_strategy = (sw > 0.0);
    ctx.sw_hi = sw * hi_scale;
    ctx.sw_lo = sw * lo_scale;
    if (compact_tree_) {
      if (root_lo) traverse_lo<MultiThreaded, false, false, true>(root_node_, ctx);
      else traverse_hi<MultiThreaded, false, false, true>(root_node_, ctx);
    } else {
      if (root_lo) traverse_lo<MultiThreaded, false, false, false>(root_node_, ctx);
      else traverse_hi<MultiThreaded, false, false, false>(root_node_, ctx);
    }
  }
  return i;
}

void MccfrTrainer::worker_body(int tid) {
  uint64_t my_gen = 0;
  for (;;) {
    int kind = 0;
    {
      std::unique_lock<std::mutex> lk(pool_mu_);
      pool_cv_.wait(lk, [&] { return job_gen_ != my_gen; });
      my_gen = job_gen_;
      kind = job_kind_;
    }
    if (kind == 3) return;

    if (kind == 1) {
      FastRng rng = rngs_[tid];
      std::mt19937_64& lrng = legacy_rngs_[tid];
      PreflopLocalBuf* pre_buf = use_pre_buf_ ? &pre_bufs_[tid] : nullptr;
      const uint64_t end = chunk_end_;
      uint64_t since_flush = 0;
      PendingRegret pending[kMaxPending];

      for (;;) {
        if (stop_requested_.load(std::memory_order_relaxed)) break;
        const uint64_t b0 = next_iter_.fetch_add(kBatchSize, std::memory_order_relaxed);
        if (b0 >= end) break;
        const uint64_t b1 = std::min(b0 + kBatchSize, end);
        run_range<true, false>(b0, b1, rng, lrng, pre_buf, pending, since_flush);
      }
      rngs_[tid] = rng;
      if (pre_buf) flush_preflop<true>(*pre_buf);
    } else if (kind == 2) {
      // Parallel DCFR discount sweep across all threads.
      const double pos_d = discount_pos_;
      const double neg_d = discount_neg_;
      const double sum_d = discount_sum_;
      const bool has_prune = (cfg_.prune_after != UINT64_MAX);
      const size_t nt = static_cast<size_t>(cfg_.threads);
      const size_t t = static_cast<size_t>(tid);

      if (has_prune && use_node_prune_thresh_) {
        for (int s = 0; s <= 1; ++s) {
          for (int p = 0; p < 2; ++p) {
            const size_t sa = street_actions_[s][p];
            const size_t nb = static_cast<size_t>(num_buckets_[s]);
            if (sa == 0 || nb == 0) continue;
            const size_t b0 = (nb * t) / nt, b1 = (nb * (t + 1)) / nt;
            const int64_t* thr = local_prune_thresh_[s][p].data();
            int64_t* base_p = hi_regrets_.data() + street_base_[s][p];
            for (size_t b = b0; b < b1; ++b) {
              int64_t* row = base_p + b * sa;
              for (size_t i = 0; i < sa; ++i) {
                const int64_t x = row[i];
                if (x >= 0) row[i] = fast_llround(static_cast<double>(x) * pos_d);
                else if (x >= thr[i]) row[i] = fast_llround(static_cast<double>(x) * neg_d);
              }
            }
          }
        }
        for (int s = 2; s <= 3; ++s) {
          for (int p = 0; p < 2; ++p) {
            const size_t sa = street_actions_[s][p];
            const size_t nb = static_cast<size_t>(num_buckets_[s]);
            if (sa == 0 || nb == 0) continue;
            const size_t b0 = (nb * t) / nt, b1 = (nb * (t + 1)) / nt;
            const int64_t* thr = local_prune_thresh_[s][p].data();
            int32_t* base_p = lo_regrets_.data() + (street_base_[s][p] - hi_count_);
            for (size_t b = b0; b < b1; ++b) {
              int32_t* row = base_p + b * sa;
              for (size_t i = 0; i < sa; ++i) {
                const int32_t x = row[i];
                if (x >= 0) row[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * pos_d));
                else if (x >= thr[i])
                  row[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * neg_d));
              }
            }
          }
        }
      } else {
        auto discount_hi_range = [&](size_t start, size_t end, int64_t thresh) {
          const size_t len = end - start;
          const size_t a = start + (len * t) / nt, b = start + (len * (t + 1)) / nt;
          for (size_t i = a; i < b; ++i) {
            const int64_t x = hi_regrets_[i];
            if (x >= 0) {
              hi_regrets_[i] = fast_llround(static_cast<double>(x) * pos_d);
            } else if (x >= thresh) {
              hi_regrets_[i] = fast_llround(static_cast<double>(x) * neg_d);
            }
          }
        };
        discount_hi_range(0, preflop_count_,
                          has_prune ? prune_thresh_raw_[0] : std::numeric_limits<int64_t>::min());
        discount_hi_range(preflop_count_, hi_count_,
                          has_prune ? prune_thresh_raw_[1] : std::numeric_limits<int64_t>::min());

        auto discount_lo_range = [&](size_t start, size_t end, int64_t thresh) {
          const size_t len = end - start;
          const size_t a = start + (len * t) / nt, b = start + (len * (t + 1)) / nt;
          for (size_t i = a; i < b; ++i) {
            const int32_t x = lo_regrets_[i];
            if (x >= 0) {
              lo_regrets_[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * pos_d));
            } else if (x >= thresh) {
              lo_regrets_[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * neg_d));
            }
          }
        };
        const size_t lo_split = street_base_[3][0] - hi_count_;
        discount_lo_range(0, lo_split,
                          has_prune ? prune_thresh_raw_[2] : std::numeric_limits<int64_t>::min());
        discount_lo_range(lo_split, lo_count_,
                          has_prune ? prune_thresh_raw_[3] : std::numeric_limits<int64_t>::min());
      }

      if (cfg_.strategy_weight_gamma <= 0.0) {
        const size_t h0 = (hi_count_ * t) / nt, h1 = (hi_count_ * (t + 1)) / nt;
        for (size_t i = h0; i < h1; ++i)
          hi_sums_[i] = fast_ullround(static_cast<double>(hi_sums_[i]) * sum_d);
        const size_t l0 = (lo_count_ * t) / nt, l1 = (lo_count_ * (t + 1)) / nt;
        for (size_t i = l0; i < l1; ++i)
          lo_sums_[i] = static_cast<uint32_t>(fast_ullround(static_cast<double>(lo_sums_[i]) * sum_d));
      }
    } else if (kind == 4) {
      const size_t nt = static_cast<size_t>(cfg_.threads);
      const size_t t = static_cast<size_t>(tid);
      const size_t l0 = (lo_count_ * t) / nt, l1 = (lo_count_ * (t + 1)) / nt;
      for (size_t i = l0; i < l1; ++i) lo_sums_[i] >>= 1;
    } else if (kind == 5) {
      const size_t nt = static_cast<size_t>(cfg_.threads);
      const size_t t = static_cast<size_t>(tid);
      const size_t h0 = (hi_count_ * t) / nt, h1 = (hi_count_ * (t + 1)) / nt;
      for (size_t i = h0; i < h1; ++i) hi_sums_[i] >>= 1;
    }

    {
      std::lock_guard<std::mutex> lk(pool_mu_);
      if (--active_workers_ == 0) done_cv_.notify_one();
    }
  }
}

void MccfrTrainer::run_chunk(uint64_t count) {
  if (count == 0) return;
  const uint64_t end = iteration_ + count;
  if (cfg_.threads == 1) {
    FastRng rng = rngs_[0];
    std::mt19937_64& lrng = legacy_rngs_[0];
    PendingRegret pending[kMaxPending];
    uint64_t since_flush = 0;
    iteration_ = run_range<false, true>(iteration_, end, rng, lrng, nullptr, pending, since_flush);
    rngs_[0] = rng;
    return;
  }

  chunk_start_ = iteration_;
  chunk_end_ = end;
  next_iter_.store(iteration_, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lk(pool_mu_);
    active_workers_ = cfg_.threads;
    job_kind_ = 1;
    ++job_gen_;
  }
  pool_cv_.notify_all();
  {
    std::unique_lock<std::mutex> lk(pool_mu_);
    done_cv_.wait(lk, [&] { return active_workers_ == 0; });
  }
  iteration_ = std::min(next_iter_.load(std::memory_order_relaxed), end);
}

void MccfrTrainer::discount() {
  const double t = static_cast<double>(discounts_ + 1);
  const double ta = std::pow(t, cfg_.dcfr_alpha);
  const double tb = std::pow(t, cfg_.dcfr_beta);
  const double pos_d = ta / (ta + 1.0);
  const double neg_d = tb / (tb + 1.0);
  const double sum_d = std::pow(t / (t + 1.0), cfg_.dcfr_gamma);
  if (cfg_.threads == 1) {
    const bool has_prune = (cfg_.prune_after != UINT64_MAX);
    if (has_prune && use_node_prune_thresh_) {
      for (int s = 0; s <= 1; ++s) {
        for (int p = 0; p < 2; ++p) {
          const size_t sa = street_actions_[s][p];
          const size_t nb = static_cast<size_t>(num_buckets_[s]);
          if (sa == 0 || nb == 0) continue;
          const int64_t* thr = local_prune_thresh_[s][p].data();
          int64_t* base_p = hi_regrets_.data() + street_base_[s][p];
          for (size_t b = 0; b < nb; ++b) {
            int64_t* row = base_p + b * sa;
            for (size_t i = 0; i < sa; ++i) {
              const int64_t x = row[i];
              if (x >= 0) row[i] = fast_llround(static_cast<double>(x) * pos_d);
              else if (x >= thr[i]) row[i] = fast_llround(static_cast<double>(x) * neg_d);
            }
          }
        }
      }
      for (int s = 2; s <= 3; ++s) {
        for (int p = 0; p < 2; ++p) {
          const size_t sa = street_actions_[s][p];
          const size_t nb = static_cast<size_t>(num_buckets_[s]);
          if (sa == 0 || nb == 0) continue;
          const int64_t* thr = local_prune_thresh_[s][p].data();
          int32_t* base_p = lo_regrets_.data() + (street_base_[s][p] - hi_count_);
          for (size_t b = 0; b < nb; ++b) {
            int32_t* row = base_p + b * sa;
            for (size_t i = 0; i < sa; ++i) {
              const int32_t x = row[i];
              if (x >= 0) row[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * pos_d));
              else if (x >= thr[i])
                row[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * neg_d));
            }
          }
        }
      }
    } else {
      const int64_t t0 = has_prune ? prune_thresh_raw_[0] : std::numeric_limits<int64_t>::min();
      const int64_t t1 = has_prune ? prune_thresh_raw_[1] : std::numeric_limits<int64_t>::min();
      const int64_t t2 = has_prune ? prune_thresh_raw_[2] : std::numeric_limits<int64_t>::min();
      const int64_t t3 = has_prune ? prune_thresh_raw_[3] : std::numeric_limits<int64_t>::min();
      for (size_t i = 0; i < preflop_count_; ++i) {
        const int64_t x = hi_regrets_[i];
        if (x >= 0) hi_regrets_[i] = fast_llround(static_cast<double>(x) * pos_d);
        else if (x >= t0) hi_regrets_[i] = fast_llround(static_cast<double>(x) * neg_d);
      }
      for (size_t i = preflop_count_; i < hi_count_; ++i) {
        const int64_t x = hi_regrets_[i];
        if (x >= 0) hi_regrets_[i] = fast_llround(static_cast<double>(x) * pos_d);
        else if (x >= t1) hi_regrets_[i] = fast_llround(static_cast<double>(x) * neg_d);
      }
      const size_t lo_split = street_base_[3][0] - hi_count_;
      for (size_t i = 0; i < lo_split; ++i) {
        const int32_t x = lo_regrets_[i];
        if (x >= 0) lo_regrets_[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * pos_d));
        else if (x >= t2) lo_regrets_[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * neg_d));
      }
      for (size_t i = lo_split; i < lo_count_; ++i) {
        const int32_t x = lo_regrets_[i];
        if (x >= 0) lo_regrets_[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * pos_d));
        else if (x >= t3) lo_regrets_[i] = static_cast<int32_t>(fast_llround(static_cast<double>(x) * neg_d));
      }
    }
    if (cfg_.strategy_weight_gamma <= 0.0) {
      for (uint64_t& x : hi_sums_) x = fast_ullround(static_cast<double>(x) * sum_d);
      for (uint32_t& x : lo_sums_)
        x = static_cast<uint32_t>(fast_ullround(static_cast<double>(x) * sum_d));
    }
  } else {
    discount_pos_ = pos_d;
    discount_neg_ = neg_d;
    discount_sum_ = sum_d;
    {
      std::lock_guard<std::mutex> lk(pool_mu_);
      active_workers_ = cfg_.threads;
      job_kind_ = 2;
      ++job_gen_;
    }
    pool_cv_.notify_all();
    {
      std::unique_lock<std::mutex> lk(pool_mu_);
      done_cv_.wait(lk, [&] { return active_workers_ == 0; });
    }
  }
  ++discounts_;
}

void MccfrTrainer::rescale_hi_sums() {
  if (hi_count_ == 0 || hi_sum_shift_ >= 60) return;
  if (cfg_.threads == 1) {
    for (uint64_t& x : hi_sums_) x >>= 1;
  } else {
    {
      std::lock_guard<std::mutex> lk(pool_mu_);
      active_workers_ = cfg_.threads;
      job_kind_ = 5;
      ++job_gen_;
    }
    pool_cv_.notify_all();
    {
      std::unique_lock<std::mutex> lk(pool_mu_);
      done_cv_.wait(lk, [&] { return active_workers_ == 0; });
    }
  }
  ++hi_sum_shift_;
}

void MccfrTrainer::rescale_lo_sums() {
  if (lo_count_ == 0 || lo_sum_shift_ >= 60) return;
  if (cfg_.threads == 1) {
    for (uint32_t& x : lo_sums_) x >>= 1;
  } else {
    {
      std::lock_guard<std::mutex> lk(pool_mu_);
      active_workers_ = cfg_.threads;
      job_kind_ = 4;
      ++job_gen_;
    }
    pool_cv_.notify_all();
    {
      std::unique_lock<std::mutex> lk(pool_mu_);
      done_cv_.wait(lk, [&] { return active_workers_ == 0; });
    }
  }
  ++lo_sum_shift_;
}

void MccfrTrainer::release_regrets() {
  hi_regrets_.clear();
  hi_regrets_.shrink_to_fit();
  lo_regrets_.clear();
  lo_regrets_.shrink_to_fit();
  pre_bufs_.clear();
  pre_bufs_.shrink_to_fit();
}

uint64_t MccfrTrainer::next_discount_iter(uint64_t iter) const {
  const uint64_t every = cfg_.discount_every;
  if (every == 0 || iter >= cfg_.discount_until) return UINT64_MAX;
  uint64_t step = every;
  if (cfg_.discount_progressive) {
    if (iter >= every * 200) {
      step = every * 20;
    } else if (iter >= every * 20) {
      step = every * 5;
    }
  }
  const uint64_t next = (iter / step + 1) * step;
  return next <= cfg_.discount_until ? next : UINT64_MAX;
}

bool MccfrTrainer::will_discount_in(uint64_t count) const {
  if (count == 0) return false;
  const uint64_t next_d = next_discount_iter(iteration_);
  return next_d != UINT64_MAX && next_d <= iteration_ + count;
}

void MccfrTrainer::run(uint64_t iterations) {
  if (hi_regrets_.size() != hi_count_ || lo_regrets_.size() != lo_count_)
    throw std::logic_error("regrets were released");
  const uint64_t target = iteration_ + iterations;
  while (iteration_ < target && !stop_requested_.load(std::memory_order_relaxed)) {
    const uint64_t next_d = next_discount_iter(iteration_);
    const uint64_t stop = std::min(target, next_d);
    run_chunk(stop - iteration_);
    if (!defer_sum_rescale_) {
      if (hi_sum_needs_rescale_.exchange(false, std::memory_order_relaxed)) rescale_hi_sums();
      if (lo_sum_needs_rescale_.exchange(false, std::memory_order_relaxed)) rescale_lo_sums();
    }
    if (stop_requested_.load(std::memory_order_relaxed)) break;
    if (next_d != UINT64_MAX && iteration_ == next_d) discount();
  }
}

std::vector<std::string> MccfrTrainer::rng_states() const {
  std::vector<std::string> out;
  out.reserve(rngs_.size());
  for (size_t i = 0; i < rngs_.size(); ++i) {
    if (fast_ca_) {
      out.push_back(rngs_[i].serialize());
    } else {
      std::ostringstream ss;
      ss << rngs_[i].serialize() << "\n" << legacy_rngs_[i];
      out.push_back(ss.str());
    }
  }
  return out;
}

void MccfrTrainer::restore(uint64_t iteration, uint64_t discounts,
                           const std::vector<std::string>& rng_states) {
  iteration_ = iteration;
  discounts_ = discounts;
  if (rng_states.size() != rngs_.size()) {
    std::seed_seq seq{cfg_.seed, iteration};
    std::vector<uint64_t> seeds(rngs_.size());
    seq.generate(seeds.begin(), seeds.end());
    for (size_t i = 0; i < rngs_.size(); ++i) {
      rngs_[i].seed(seeds[i]);
      legacy_rngs_[i].seed(seeds[i]);
    }
    return;
  }
  for (size_t i = 0; i < rngs_.size(); ++i) {
    const std::string& s = rng_states[i];
    if (s.rfind("x256 ", 0) == 0) {
      const size_t nl = s.find('\n');
      const std::string first = nl == std::string::npos ? s : s.substr(0, nl);
      if (!rngs_[i].deserialize(first)) throw std::runtime_error("bad rng state");
      if (nl != std::string::npos) {
        std::istringstream ss(s.substr(nl + 1));
        ss >> legacy_rngs_[i];
        if (!ss) throw std::runtime_error("bad legacy rng state");
      }
    } else {
      // Legacy v1/v2 mt19937_64 state: restore legacy_rngs_ and seed FastRng deterministically.
      std::istringstream ss(s);
      ss >> legacy_rngs_[i];
      if (!ss) throw std::runtime_error("bad rng state");
      rngs_[i].seed(cfg_.seed ^ (iteration + i * 0x9e3779b97f4a7c15ull));
    }
  }
}

}  // namespace pk
