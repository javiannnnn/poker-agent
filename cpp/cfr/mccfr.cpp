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
constexpr uint64_t kPreflopFlushEvery = 2048;

inline int64_t fast_llround(double x) {
  return static_cast<int64_t>(x >= 0.0 ? x + 0.5 : x - 0.5);
}

inline uint64_t fast_ullround(double x) {
  return static_cast<uint64_t>(x + 0.5);
}

template <typename T>
void reserve_and_advise_hugepage(std::vector<T>& v, size_t n) {
  v.reserve(n);
#ifdef __linux__
  if (n * sizeof(T) >= (2u << 20)) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(v.data());
    const uintptr_t aligned = addr & ~uintptr_t{4095};
    const size_t len = (addr - aligned) + n * sizeof(T);
    madvise(reinterpret_cast<void*>(aligned), len, MADV_HUGEPAGE);
  }
#endif
  v.assign(n, T{});
}

}  // namespace

MccfrTrainer::MccfrTrainer(const BettingTree& tree, const Dealer& dealer, MccfrConfig cfg)
    : tree_(tree), dealer_(dealer), fast_ca_(dealer.fast_abstraction()), cfg_(cfg) {
  if (cfg_.threads < 1) throw std::invalid_argument("threads must be >= 1");

  for (int s = 0; s < 4; ++s) num_buckets_[s] = dealer_.num_buckets(s);

  const size_t n_nodes = tree_.num_nodes();
  nodes_.resize(n_nodes);
  street_actions_.fill(0);

  for (uint32_t n = 0; n < n_nodes; ++n) {
    const Node& src = tree_.node(n);
    TrainNode& dst = nodes_[n];
    dst.player = src.player;
    dst.street = src.street;
    dst.num_actions = src.num_actions;
    dst.first_child = src.first_child;
    dst.contrib[0] = src.contrib[0];
    dst.contrib[1] = src.contrib[1];
    dst.flags = (src.fold_terminal ? 1u : 0u) | (src.folder == 1 ? 2u : 0u);
    if (src.player == -1) continue;
    if (src.num_actions > kMaxActions) throw std::invalid_argument("node has too many actions");
    dst.local_offset = static_cast<uint32_t>(street_actions_[src.street]);
    street_actions_[src.street] += src.num_actions;

    uint16_t nt_mask = 0;
    for (int a = 0; a < src.num_actions; ++a) {
      const Node& ch = tree_.node(src.first_child + a);
      if (ch.player != -1) nt_mask |= static_cast<uint16_t>(1u << a);
    }
    dst.non_terminal_mask = nt_mask;
    if (src.num_actions > 0) {
      const Node& c0 = tree_.node(src.first_child);
      if (c0.player == -1 && c0.fold_terminal && c0.folder == src.player) {
        dst.contrib[src.player] = c0.contrib[src.player];
        dst.flags |= 4u;
      }
    }
  }

  size_t off = 0;
  for (int s = 0; s < 4; ++s) {
    street_base_[s] = off;
    off += static_cast<size_t>(num_buckets_[s]) * street_actions_[s];
  }
  preflop_count_ = static_cast<size_t>(num_buckets_[0]) * street_actions_[0];
  hi_count_ = preflop_count_ + static_cast<size_t>(num_buckets_[1]) * street_actions_[1];
  lo_count_ = off - hi_count_;
  total_ia_ = off;

  reserve_and_advise_hugepage(hi_regrets_, hi_count_);
  reserve_and_advise_hugepage(lo_regrets_, lo_count_);
  reserve_and_advise_hugepage(strategy_sums_, total_ia_);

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

  for (int s = 0; s < 4; ++s) {
    const float thr = std::isnan(cfg_.prune_thresholds[s]) ? cfg_.prune_threshold : cfg_.prune_thresholds[s];
    const int64_t scale = (s <= 1) ? kHiRegretScale : kLoRegretScale;
    prune_thresh_raw_[s] = static_cast<int64_t>(static_cast<double>(thr) * static_cast<double>(scale));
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
  const TrainNode& tn = nodes_[node];
  return street_base_[tn.street] + static_cast<size_t>(bucket) * street_actions_[tn.street] +
         tn.local_offset;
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
  return static_cast<double>(strategy_sums_[global_idx]) / kSumScale;
}

void MccfrTrainer::set_strategy_sum(size_t global_idx, double val) {
  if (val <= 0.0 || !std::isfinite(val)) {
    strategy_sums_[global_idx] = 0;
  } else {
    strategy_sums_[global_idx] = static_cast<uint64_t>(std::llround(val * kSumScale));
  }
}

template <bool MultiThreaded>
inline int64_t MccfrTrainer::load_regret_raw(size_t idx, bool is_hi,
                                             const PreflopLocalBuf* pre_buf) const {
  if (is_hi) {
    int64_t v;
    if constexpr (MultiThreaded) {
      v = std::atomic_ref<int64_t>(const_cast<int64_t&>(hi_regrets_[idx]))
              .load(std::memory_order_relaxed);
      if (pre_buf && idx < preflop_count_) v += pre_buf->reg[idx];
    } else {
      v = hi_regrets_[idx];
    }
    return v;
  }
  const size_t lo_i = idx - hi_count_;
  if constexpr (MultiThreaded) {
    return std::atomic_ref<int32_t>(const_cast<int32_t&>(lo_regrets_[lo_i]))
        .load(std::memory_order_relaxed);
  } else {
    return lo_regrets_[lo_i];
  }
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
inline void MccfrTrainer::add_sum_raw(size_t idx, uint64_t delta, bool is_preflop,
                                      PreflopLocalBuf* pre_buf) {
  if (delta == 0) return;
  if constexpr (MultiThreaded) {
    if (pre_buf && is_preflop) {
      pre_buf->sum[idx] += delta;
      if (!pre_buf->mark_sum[idx]) {
        pre_buf->mark_sum[idx] = 1;
        pre_buf->dirty_sum.push_back(static_cast<uint32_t>(idx));
      }
      return;
    }
    std::atomic_ref<uint64_t> ref(strategy_sums_[idx]);
    ref.store(ref.load(std::memory_order_relaxed) + delta, std::memory_order_relaxed);
  } else {
    strategy_sums_[idx] += delta;
  }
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
    if (d != 0)
      std::atomic_ref<uint64_t>(strategy_sums_[idx]).fetch_add(d, std::memory_order_relaxed);
  }
  buf.dirty_sum.clear();
}

std::vector<float> MccfrTrainer::current_strategy(uint32_t node, uint16_t bucket) const {
  if (hi_regrets_.size() != hi_count_ || lo_regrets_.size() != lo_count_)
    throw std::logic_error("regrets were released");
  const TrainNode& tn = nodes_[node];
  const int na = tn.num_actions;
  const bool is_hi = tn.street <= 1;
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
  const int na = nodes_[node].num_actions;
  const size_t base = infoset_index(node, bucket);
  double sum = 0.0;
  for (int a = 0; a < na; ++a) sum += static_cast<double>(strategy_sums_[base + a]);
  if (sum > 0.0) {
    const double inv = 1.0 / sum;
    for (int a = 0; a < na; ++a)
      out[a] = static_cast<float>(static_cast<double>(strategy_sums_[base + a]) * inv);
  } else {
    const float u = 1.0f / static_cast<float>(na);
    for (int a = 0; a < na; ++a) out[a] = u;
  }
}

std::vector<float> MccfrTrainer::average_strategy(uint32_t node, uint16_t bucket) const {
  std::vector<float> out(nodes_[node].num_actions);
  average_strategy_into(node, bucket, out.data());
  return out;
}

template <bool MultiThreaded, bool BufferRegrets, bool Lazy>
float MccfrTrainer::traverse(uint32_t n, const Pass& pass, const void* deal_ptr, DealPtrs& ptrs,
                             FastRng& rng, PreflopLocalBuf* pre_buf, PendingRegret* pending,
                             int& n_pending) {
  const int traverser = pass.traverser;
  const TrainNode& tn = nodes_[n];
  if (tn.player == -1) {
    const int opp = 1 - traverser;
    if (tn.flags & 1u) {
      const int folder = (tn.flags & 2u) ? 1 : 0;
      return static_cast<float>(folder == traverser ? -tn.contrib[traverser] : tn.contrib[opp]);
    }
    const int8_t sd = Lazy ? static_cast<const LazyDeal*>(deal_ptr)->get_showdown()
                           : static_cast<const Deal*>(deal_ptr)->showdown;
    if (sd == 0) return 0.0f;
    const bool win = (sd == 1) == (traverser == 0);
    return static_cast<float>(win ? tn.contrib[opp] : -tn.contrib[traverser]);
  }

  const int p = tn.player;
  const int s = tn.street;
  size_t b_base = ptrs.base[p][s];
  if (b_base == SIZE_MAX) {
    const uint16_t b = Lazy ? static_cast<const LazyDeal*>(deal_ptr)->get_bucket(p, s)
                            : static_cast<const Deal*>(deal_ptr)->bucket[p][s];
    b_base = street_base_[s] + static_cast<size_t>(b) * street_actions_[s];
    ptrs.base[p][s] = b_base;
  }
  const size_t base = b_base + tn.local_offset;
  const int na = tn.num_actions;
  const bool is_hi = (s <= 1);

  int64_t r_raw[kMaxActions];
  int64_t pos[kMaxActions];
  int64_t pos_sum = 0;
  for (int a = 0; a < na; ++a) {
    const int64_t r = load_regret_raw<MultiThreaded>(base + a, is_hi, pre_buf);
    r_raw[a] = r;
    const int64_t pr = r > 0 ? r : 0;
    pos[a] = pr;
    pos_sum += pr;
  }

  if (p == traverser) {
    float util[kMaxActions];
    bool explored[kMaxActions];
    float node_util = 0.0f;
    const int64_t scale = is_hi ? kHiRegretScale : kLoRegretScale;
    const int64_t prune_thresh = prune_thresh_raw_[s];
    const float inv_sum = pos_sum > 0 ? 1.0f / static_cast<float>(pos_sum) : 1.0f / static_cast<float>(na);

    for (int a = 0; a < na; ++a) {
      const float prob = pos_sum > 0 ? static_cast<float>(pos[a]) * inv_sum : inv_sum;
      const bool is_nt = (tn.non_terminal_mask & (1u << a)) != 0;
      if (pass.prune && prob == 0.0f && is_nt && r_raw[a] < prune_thresh) {
        explored[a] = false;
        continue;
      }
      explored[a] = true;
      if (a == 0 && (tn.flags & 4u)) {
        util[0] = static_cast<float>(-tn.contrib[traverser]);
      } else {
        util[a] = traverse<MultiThreaded, BufferRegrets, Lazy>(
            tn.first_child + a, pass, deal_ptr, ptrs, rng, pre_buf, pending, n_pending);
      }
      node_util += prob * util[a];
    }

    for (int a = 0; a < na; ++a) {
      if (!explored[a]) continue;
      const double diff = static_cast<double>(util[a]) - static_cast<double>(node_util);
      const int64_t delta = fast_llround(diff * static_cast<double>(scale));
      if (delta == 0) continue;
      if (!is_hi && ((delta < 0 && r_raw[a] <= kLoRegretFloor) ||
                     (delta > 0 && r_raw[a] >= kLoRegretCeil)))
        continue;
      if constexpr (BufferRegrets) {
        if (n_pending < kMaxPending) {
          pending[n_pending++] = {base + a, delta, is_hi};
        } else {
          add_regret_raw<MultiThreaded>(base + a, delta, is_hi, pre_buf);
        }
      } else {
        add_regret_raw<MultiThreaded>(base + a, delta, is_hi, pre_buf);
      }
    }
    return node_util;
  }

  // Opponent node: update average strategy only when strategy_weight > 0.
  int pick = na - 1;
  if (pass.strategy_weight > 0.0) {
    const double sw = pass.strategy_weight * kSumScale;
    const bool is_pre = (s == 0);
    if (pos_sum > 0) {
      const double sum_d = static_cast<double>(pos_sum);
      const double inv = 1.0 / sum_d;
      for (int a = 0; a < na; ++a) {
        if (pos[a] > 0) {
          const uint64_t d = fast_ullround(static_cast<double>(pos[a]) * inv * sw);
          add_sum_raw<MultiThreaded>(base + a, d, is_pre, pre_buf);
        }
      }
      int64_t r = static_cast<int64_t>(rng.uniform_u64(static_cast<uint64_t>(pos_sum)));
      for (int a = 0; a < na; ++a) {
        if ((r -= pos[a]) < 0) {
          pick = a;
          break;
        }
      }
    } else {
      const uint64_t d = fast_ullround(sw / static_cast<double>(na));
      for (int a = 0; a < na; ++a) add_sum_raw<MultiThreaded>(base + a, d, is_pre, pre_buf);
      pick = static_cast<int>(rng.uniform_u32(static_cast<uint32_t>(na)));
    }
  } else {
    // 87.5% of iterations (with strategy_every=8): sample without normalizing!
    if (pos_sum > 0) {
      int64_t r = static_cast<int64_t>(rng.uniform_u64(static_cast<uint64_t>(pos_sum)));
      for (int a = 0; a < na; ++a) {
        if ((r -= pos[a]) < 0) {
          pick = a;
          break;
        }
      }
    } else {
      pick = static_cast<int>(rng.uniform_u32(static_cast<uint32_t>(na)));
    }
  }
  if (pick == 0 && (tn.flags & 4u)) return static_cast<float>(tn.contrib[p]);
  return traverse<MultiThreaded, BufferRegrets, Lazy>(
      tn.first_child + pick, pass, deal_ptr, ptrs, rng, pre_buf, pending, n_pending);
}

inline double MccfrTrainer::iter_strategy_weight(uint64_t i) const {
  if (cfg_.strategy_every > 1 && (((i >> 1) % cfg_.strategy_every) != 0)) return 0.0;
  double w = static_cast<double>(cfg_.strategy_every);
  if (cfg_.strategy_weight_gamma > 0.0) {
    const double t = 1.0 + static_cast<double>(i) /
                               static_cast<double>(std::max<uint64_t>(1, cfg_.strategy_weight_period));
    w *= (cfg_.strategy_weight_gamma == 1.0) ? t : std::pow(t, cfg_.strategy_weight_gamma);
  }
  return w;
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
      FastRng& rng = rngs_[tid];
      std::mt19937_64& lrng = legacy_rngs_[tid];
      PreflopLocalBuf* pre_buf = use_pre_buf_ ? &pre_bufs_[tid] : nullptr;
      const uint64_t end = chunk_end_;
      uint64_t since_flush = 0;

      for (;;) {
        if (stop_requested_.load(std::memory_order_relaxed)) break;
        const uint64_t b0 = next_iter_.fetch_add(kBatchSize, std::memory_order_relaxed);
        if (b0 >= end) break;
        const uint64_t b1 = std::min(b0 + kBatchSize, end);

        if (fast_ca_) {
          PendingRegret pending[kMaxPending];
          uint64_t i = b0;
          for (; i + 3 < b1; i += 4) {
            Card cards[9];
            HunlDealer::deal_cards_fast(rng, cards);
            LazyDeal deal;
            deal.init(fast_ca_, cards);
            DealPtrs ptrs;
            for (int pp = 0; pp < 2; ++pp)
              for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
            const bool prune0 = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const bool prune1 = (i + 1 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const double sw0 = iter_strategy_weight(i);
            const double sw1 = iter_strategy_weight(i + 1);
            int n_pending = 0;
            traverse<true, true, true>(tree_.root(), {static_cast<int>(i & 1u), prune0, sw0},
                                       &deal, ptrs, rng, pre_buf, pending, n_pending);
            int unused = 0;
            traverse<true, false, true>(tree_.root(), {static_cast<int>((i + 1) & 1u), prune1, sw1},
                                        &deal, ptrs, rng, pre_buf, nullptr, unused);
            for (int k = 0; k < n_pending; ++k)
              add_regret_raw<true>(pending[k].idx, pending[k].delta, pending[k].is_hi, pre_buf);

            // Seat-swapped duplicate deal on the same board: reuses all 6 bucket lookups + showdown.
            LazyDeal swapped_deal;
            swapped_deal.ca = deal.ca;
            swapped_deal.cards[0] = deal.cards[2];
            swapped_deal.cards[1] = deal.cards[3];
            swapped_deal.cards[2] = deal.cards[0];
            swapped_deal.cards[3] = deal.cards[1];
            std::memcpy(swapped_deal.cards + 4, deal.cards + 4, 5);
            DealPtrs swapped_ptrs;
            for (int ss = 0; ss < 4; ++ss) {
              swapped_deal.bucket[0][ss] = deal.bucket[1][ss];
              swapped_deal.bucket[1][ss] = deal.bucket[0][ss];
              swapped_ptrs.base[0][ss] = ptrs.base[1][ss];
              swapped_ptrs.base[1][ss] = ptrs.base[0][ss];
            }
            swapped_deal.showdown =
                (deal.showdown == 2) ? int8_t{2} : static_cast<int8_t>(-deal.showdown);
            const bool prune2 = (i + 2 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const bool prune3 = (i + 3 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const double sw2 = iter_strategy_weight(i + 2);
            const double sw3 = iter_strategy_weight(i + 3);
            int n_pending2 = 0;
            traverse<true, true, true>(tree_.root(), {static_cast<int>((i + 2) & 1u), prune2, sw2},
                                       &swapped_deal, swapped_ptrs, rng, pre_buf, pending, n_pending2);
            traverse<true, false, true>(tree_.root(), {static_cast<int>((i + 3) & 1u), prune3, sw3},
                                        &swapped_deal, swapped_ptrs, rng, pre_buf, nullptr, unused);
            for (int k = 0; k < n_pending2; ++k)
              add_regret_raw<true>(pending[k].idx, pending[k].delta, pending[k].is_hi, pre_buf);

            if (pre_buf && (since_flush += 4) >= kPreflopFlushEvery) {
              flush_preflop<true>(*pre_buf);
              since_flush = 0;
            }
          }
          for (; i + 1 < b1; i += 2) {
            Card cards[9];
            HunlDealer::deal_cards_fast(rng, cards);
            LazyDeal deal;
            deal.init(fast_ca_, cards);
            DealPtrs ptrs;
            for (int pp = 0; pp < 2; ++pp)
              for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
            const bool prune0 = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const bool prune1 = (i + 1 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const double sw0 = iter_strategy_weight(i);
            const double sw1 = iter_strategy_weight(i + 1);
            int n_pending = 0;
            traverse<true, true, true>(tree_.root(), {static_cast<int>(i & 1u), prune0, sw0},
                                       &deal, ptrs, rng, pre_buf, pending, n_pending);
            int unused = 0;
            traverse<true, false, true>(tree_.root(), {static_cast<int>((i + 1) & 1u), prune1, sw1},
                                        &deal, ptrs, rng, pre_buf, nullptr, unused);
            for (int k = 0; k < n_pending; ++k)
              add_regret_raw<true>(pending[k].idx, pending[k].delta, pending[k].is_hi, pre_buf);
            if (pre_buf && (since_flush += 2) >= kPreflopFlushEvery) {
              flush_preflop<true>(*pre_buf);
              since_flush = 0;
            }
          }
          for (; i < b1; ++i) {
            Card cards[9];
            HunlDealer::deal_cards_fast(rng, cards);
            LazyDeal deal;
            deal.init(fast_ca_, cards);
            DealPtrs ptrs;
            for (int pp = 0; pp < 2; ++pp)
              for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
            const bool prune = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const double sw = iter_strategy_weight(i);
            int unused = 0;
            traverse<true, false, true>(tree_.root(), {static_cast<int>(i & 1u), prune, sw},
                                        &deal, ptrs, rng, pre_buf, nullptr, unused);
            if (pre_buf && ++since_flush >= kPreflopFlushEvery) {
              flush_preflop<true>(*pre_buf);
              since_flush = 0;
            }
          }
        } else {
          for (uint64_t i = b0; i < b1; ++i) {
            const Deal deal = dealer_.deal(lrng);
            DealPtrs ptrs;
            for (int pp = 0; pp < 2; ++pp)
              for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
            const bool prune = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
            const double sw = iter_strategy_weight(i);
            int unused = 0;
            traverse<true, false, false>(tree_.root(), {static_cast<int>(i & 1u), prune, sw},
                                         &deal, ptrs, rng, pre_buf, nullptr, unused);
          }
        }
      }
      if (pre_buf) flush_preflop<true>(*pre_buf);
    } else if (kind == 2) {
      // Parallel DCFR discount sweep across all threads.
      const double pos_d = discount_pos_;
      const double neg_d = discount_neg_;
      const double sum_d = discount_sum_;
      const bool has_prune = (cfg_.prune_after != UINT64_MAX);
      const size_t nt = static_cast<size_t>(cfg_.threads);
      const size_t t = static_cast<size_t>(tid);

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
      const size_t lo_split = street_base_[3] - hi_count_;
      discount_lo_range(0, lo_split,
                        has_prune ? prune_thresh_raw_[2] : std::numeric_limits<int64_t>::min());
      discount_lo_range(lo_split, lo_count_,
                        has_prune ? prune_thresh_raw_[3] : std::numeric_limits<int64_t>::min());

      if (cfg_.strategy_weight_gamma <= 0.0) {
        const size_t s0 = (total_ia_ * t) / nt, s1 = (total_ia_ * (t + 1)) / nt;
        for (size_t i = s0; i < s1; ++i)
          strategy_sums_[i] = fast_ullround(static_cast<double>(strategy_sums_[i]) * sum_d);
      }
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
    FastRng& rng = rngs_[0];
    std::mt19937_64& lrng = legacy_rngs_[0];
    PendingRegret pending[kMaxPending];

    if (fast_ca_) {
      uint64_t i = iteration_;
      for (; i + 3 < end; i += 4) {
        if (stop_requested_.load(std::memory_order_relaxed)) break;
        Card cards[9];
        HunlDealer::deal_cards_fast(rng, cards);
        LazyDeal deal;
        deal.init(fast_ca_, cards);
        DealPtrs ptrs;
        for (int pp = 0; pp < 2; ++pp)
          for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
        const bool prune0 = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const bool prune1 = (i + 1 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const double sw0 = iter_strategy_weight(i);
        const double sw1 = iter_strategy_weight(i + 1);
        int n_pending = 0;
        traverse<false, true, true>(tree_.root(), {static_cast<int>(i & 1u), prune0, sw0},
                                    &deal, ptrs, rng, nullptr, pending, n_pending);
        int unused = 0;
        traverse<false, false, true>(tree_.root(), {static_cast<int>((i + 1) & 1u), prune1, sw1},
                                     &deal, ptrs, rng, nullptr, nullptr, unused);
        for (int k = 0; k < n_pending; ++k)
          add_regret_raw<false>(pending[k].idx, pending[k].delta, pending[k].is_hi, nullptr);

        LazyDeal swapped_deal;
        swapped_deal.ca = deal.ca;
        swapped_deal.cards[0] = deal.cards[2];
        swapped_deal.cards[1] = deal.cards[3];
        swapped_deal.cards[2] = deal.cards[0];
        swapped_deal.cards[3] = deal.cards[1];
        std::memcpy(swapped_deal.cards + 4, deal.cards + 4, 5);
        DealPtrs swapped_ptrs;
        for (int ss = 0; ss < 4; ++ss) {
          swapped_deal.bucket[0][ss] = deal.bucket[1][ss];
          swapped_deal.bucket[1][ss] = deal.bucket[0][ss];
          swapped_ptrs.base[0][ss] = ptrs.base[1][ss];
          swapped_ptrs.base[1][ss] = ptrs.base[0][ss];
        }
        swapped_deal.showdown =
            (deal.showdown == 2) ? int8_t{2} : static_cast<int8_t>(-deal.showdown);
        const bool prune2 = (i + 2 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const bool prune3 = (i + 3 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const double sw2 = iter_strategy_weight(i + 2);
        const double sw3 = iter_strategy_weight(i + 3);
        int n_pending2 = 0;
        traverse<false, true, true>(tree_.root(), {static_cast<int>((i + 2) & 1u), prune2, sw2},
                                    &swapped_deal, swapped_ptrs, rng, nullptr, pending, n_pending2);
        traverse<false, false, true>(tree_.root(), {static_cast<int>((i + 3) & 1u), prune3, sw3},
                                     &swapped_deal, swapped_ptrs, rng, nullptr, nullptr, unused);
        for (int k = 0; k < n_pending2; ++k)
          add_regret_raw<false>(pending[k].idx, pending[k].delta, pending[k].is_hi, nullptr);
      }
      for (; i + 1 < end; i += 2) {
        if (stop_requested_.load(std::memory_order_relaxed)) break;
        Card cards[9];
        HunlDealer::deal_cards_fast(rng, cards);
        LazyDeal deal;
        deal.init(fast_ca_, cards);
        DealPtrs ptrs;
        for (int pp = 0; pp < 2; ++pp)
          for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
        const bool prune0 = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const bool prune1 = (i + 1 >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const double sw0 = iter_strategy_weight(i);
        const double sw1 = iter_strategy_weight(i + 1);
        int n_pending = 0;
        traverse<false, true, true>(tree_.root(), {static_cast<int>(i & 1u), prune0, sw0},
                                    &deal, ptrs, rng, nullptr, pending, n_pending);
        int unused = 0;
        traverse<false, false, true>(tree_.root(), {static_cast<int>((i + 1) & 1u), prune1, sw1},
                                     &deal, ptrs, rng, nullptr, nullptr, unused);
        for (int k = 0; k < n_pending; ++k)
          add_regret_raw<false>(pending[k].idx, pending[k].delta, pending[k].is_hi, nullptr);
      }
      for (; i < end; ++i) {
        if (stop_requested_.load(std::memory_order_relaxed)) break;
        Card cards[9];
        HunlDealer::deal_cards_fast(rng, cards);
        LazyDeal deal;
        deal.init(fast_ca_, cards);
        DealPtrs ptrs;
        for (int pp = 0; pp < 2; ++pp)
          for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
        const bool prune = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const double sw = iter_strategy_weight(i);
        int unused = 0;
        traverse<false, false, true>(tree_.root(), {static_cast<int>(i & 1u), prune, sw},
                                     &deal, ptrs, rng, nullptr, nullptr, unused);
      }
      iteration_ = i;
    } else {
      uint64_t i = iteration_;
      for (; i < end; ++i) {
        if (stop_requested_.load(std::memory_order_relaxed)) break;
        const Deal deal = dealer_.deal(lrng);
        DealPtrs ptrs;
        for (int pp = 0; pp < 2; ++pp)
          for (int ss = 0; ss < 4; ++ss) ptrs.base[pp][ss] = SIZE_MAX;
        const bool prune = (i >= cfg_.prune_after) && (rng.uniform_f64() < cfg_.prune_prob);
        const double sw = iter_strategy_weight(i);
        int unused = 0;
        traverse<false, false, false>(tree_.root(), {static_cast<int>(i & 1u), prune, sw},
                                      &deal, ptrs, rng, nullptr, nullptr, unused);
      }
      iteration_ = i;
    }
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
    const size_t lo_split = street_base_[3] - hi_count_;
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
    if (cfg_.strategy_weight_gamma <= 0.0) {
      for (uint64_t& x : strategy_sums_) x = fast_ullround(static_cast<double>(x) * sum_d);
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

void MccfrTrainer::release_regrets() {
  hi_regrets_.clear();
  hi_regrets_.shrink_to_fit();
  lo_regrets_.clear();
  lo_regrets_.shrink_to_fit();
  pre_bufs_.clear();
  pre_bufs_.shrink_to_fit();
}

bool MccfrTrainer::will_discount_in(uint64_t count) const {
  const uint64_t every = cfg_.discount_every;
  if (every == 0 || count == 0 || iteration_ >= cfg_.discount_until) return false;
  const uint64_t next_d = (iteration_ / every + 1) * every;
  return next_d <= cfg_.discount_until && next_d <= iteration_ + count;
}

void MccfrTrainer::run(uint64_t iterations) {
  if (hi_regrets_.size() != hi_count_ || lo_regrets_.size() != lo_count_)
    throw std::logic_error("regrets were released");
  const uint64_t target = iteration_ + iterations;
  const uint64_t every = cfg_.discount_every;
  while (iteration_ < target && !stop_requested_.load(std::memory_order_relaxed)) {
    uint64_t stop = target;
    if (every && iteration_ < cfg_.discount_until)
      stop = std::min(stop, (iteration_ / every + 1) * every);
    run_chunk(stop - iteration_);
    if (stop_requested_.load(std::memory_order_relaxed)) break;
    if (every && iteration_ % every == 0 && iteration_ <= cfg_.discount_until) discount();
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
