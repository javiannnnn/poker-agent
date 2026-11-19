#include "cfr/mccfr.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace pk {
namespace {
constexpr int kMaxActions = 32;
}

MccfrTrainer::MccfrTrainer(const BettingTree& tree, const Dealer& dealer, MccfrConfig cfg)
    : tree_(tree), dealer_(dealer), cfg_(cfg) {
  if (cfg_.threads < 1) throw std::invalid_argument("threads must be >= 1");
  offset_.assign(tree_.num_nodes(), 0);
  size_t total = 0;
  for (uint32_t n = 0; n < tree_.num_nodes(); ++n) {
    const Node& node = tree_.node(n);
    if (node.player == -1) continue;
    if (node.num_actions > kMaxActions) throw std::invalid_argument("node has too many actions");
    offset_[n] = total;
    total += static_cast<size_t>(dealer_.num_buckets(node.street)) * node.num_actions;
  }
  regrets_.assign(total, 0.0f);
  strategy_sums_.assign(total, 0.0);
  std::seed_seq seq{cfg_.seed};
  std::vector<uint64_t> seeds(cfg_.threads);
  seq.generate(seeds.begin(), seeds.end());
  for (uint64_t s : seeds) rngs_.emplace_back(s);
}

size_t MccfrTrainer::infoset_index(uint32_t node, uint16_t bucket) const {
  return offset_[node] + static_cast<size_t>(bucket) * tree_.node(node).num_actions;
}

float MccfrTrainer::load_regret(size_t i) const {
  if (cfg_.threads == 1) return regrets_[i];
  return std::atomic_ref<float>(const_cast<float&>(regrets_[i])).load(std::memory_order_relaxed);
}

template <typename T>
void MccfrTrainer::add(std::vector<T>& v, size_t i, T delta) {
  if (cfg_.threads == 1) {
    v[i] += delta;
    return;
  }
  std::atomic_ref<T>(v[i]).fetch_add(delta, std::memory_order_relaxed);
}

void MccfrTrainer::regret_matching(size_t base, int num_actions, double* out) const {
  double sum = 0;
  for (int a = 0; a < num_actions; ++a) {
    const float r = load_regret(base + a);
    out[a] = std::isfinite(r) && r > 0 ? r : 0.0;
    sum += out[a];
  }
  for (int a = 0; a < num_actions; ++a) out[a] = sum > 0 ? out[a] / sum : 1.0 / num_actions;
}

std::vector<float> MccfrTrainer::current_strategy(uint32_t node, uint16_t bucket) const {
  if (regrets_.size() != strategy_sums_.size()) throw std::logic_error("regrets were released");
  const int na = tree_.node(node).num_actions;
  double s[kMaxActions];
  regret_matching(infoset_index(node, bucket), na, s);
  return {s, s + na};
}

std::vector<float> MccfrTrainer::average_strategy(uint32_t node, uint16_t bucket) const {
  const int na = tree_.node(node).num_actions;
  const size_t base = infoset_index(node, bucket);
  double sum = 0;
  for (int a = 0; a < na; ++a) {
    const double x = strategy_sums_[base + a];
    if (std::isfinite(x) && x > 0) sum += x;
  }
  std::vector<float> out(na);
  for (int a = 0; a < na; ++a) {
    const double x = strategy_sums_[base + a];
    out[a] = sum > 0 ? static_cast<float>((std::isfinite(x) && x > 0 ? x : 0) / sum) : 1.0f / na;
  }
  return out;
}

size_t MccfrTrainer::count_nonfinite() const {
  size_t n = 0;
  for (float x : regrets_) n += !std::isfinite(x);
  for (double x : strategy_sums_) n += !std::isfinite(x);
  return n;
}

double MccfrTrainer::traverse(uint32_t n, const Pass& pass, const Deal& deal, std::mt19937_64& rng) {
  const int traverser = pass.traverser;
  const Node& node = tree_.node(n);
  if (node.player == -1) {
    const int opp = 1 - traverser;
    if (node.fold_terminal)
      return node.folder == traverser ? -node.contrib[traverser] : node.contrib[opp];
    if (deal.showdown == 0) return 0.0;
    const bool win = (deal.showdown == 1) == (traverser == 0);
    return win ? node.contrib[opp] : -node.contrib[traverser];
  }
  const int na = node.num_actions;
  const size_t base = infoset_index(n, deal.bucket[node.player][node.street]);
  double sigma[kMaxActions];
  regret_matching(base, na, sigma);

  if (node.player == traverser) {
    double util[kMaxActions], node_util = 0;
    bool explored[kMaxActions];
    for (int a = 0; a < na; ++a) {
      const uint32_t child = tree_.child(n, a);
      // Only actions played with probability 0 are skipped, so node_util is exact.
      explored[a] = !(pass.prune && sigma[a] == 0.0 && tree_.node(child).player != -1 &&
                      load_regret(base + a) < cfg_.prune_threshold);
      if (!explored[a]) continue;
      util[a] = traverse(child, pass, deal, rng);
      node_util += sigma[a] * util[a];
    }
    for (int a = 0; a < na; ++a)
      if (explored[a]) add(regrets_, base + a, static_cast<float>(util[a] - node_util));
    return node_util;
  }
  if (pass.strategy_weight > 0)
    for (int a = 0; a < na; ++a) add(strategy_sums_, base + a, sigma[a] * pass.strategy_weight);
  double r = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
  int pick = na - 1;
  for (int a = 0; a < na; ++a) {
    if ((r -= sigma[a]) < 0) {
      pick = a;
      break;
    }
  }
  return traverse(tree_.child(n, pick), pass, deal, rng);
}

void MccfrTrainer::run_chunk(uint64_t count) {
  const uint64_t end = iteration_ + count;
  std::atomic<uint64_t> next{iteration_};
  auto worker = [&](int t) {
    std::mt19937_64& rng = rngs_[t];
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    for (uint64_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < end;) {
      const Deal deal = dealer_.deal(rng);
      // Extra random draws happen only when an option is on, so defaults stay bit-identical.
      Pass pass{static_cast<int>(i % 2), false, 1.0};
      if (i >= cfg_.prune_after) pass.prune = unit(rng) < cfg_.prune_prob;
      if (cfg_.strategy_every > 1)
        pass.strategy_weight = unit(rng) * cfg_.strategy_every < 1.0 ? cfg_.strategy_every : 0.0;
      traverse(tree_.root(), pass, deal, rng);
    }
  };
  if (cfg_.threads == 1) {
    worker(0);
    return;
  }
  std::vector<std::thread> pool;
  for (int t = 0; t < cfg_.threads; ++t) pool.emplace_back(worker, t);
  for (auto& th : pool) th.join();
}

void MccfrTrainer::discount() {
  const double d = static_cast<double>(discounts_ + 1) / (discounts_ + 2);
  for (float& x : regrets_) x = static_cast<float>(x * d);
  for (double& x : strategy_sums_) x *= d;
  ++discounts_;
}

void MccfrTrainer::release_regrets() {
  regrets_.clear();
  regrets_.shrink_to_fit();
}

void MccfrTrainer::run(uint64_t iterations) {
  if (regrets_.size() != strategy_sums_.size()) throw std::logic_error("regrets were released");
  const uint64_t target = iteration_ + iterations;
  const uint64_t every = cfg_.discount_every;
  while (iteration_ < target) {
    uint64_t stop = target;
    if (every && iteration_ < cfg_.discount_until)
      stop = std::min(stop, (iteration_ / every + 1) * every);
    run_chunk(stop - iteration_);
    iteration_ = stop;
    if (every && iteration_ % every == 0 && iteration_ <= cfg_.discount_until) discount();
  }
}

std::vector<std::string> MccfrTrainer::rng_states() const {
  std::vector<std::string> out;
  for (const auto& r : rngs_) {
    std::ostringstream ss;
    ss << r;
    out.push_back(ss.str());
  }
  return out;
}

void MccfrTrainer::restore(uint64_t iteration, uint64_t discounts,
                           const std::vector<std::string>& rng_states) {
  iteration_ = iteration;
  discounts_ = discounts;
  if (rng_states.size() != rngs_.size()) {
    // Different thread count: continue with fresh, deterministic streams.
    std::seed_seq seq{cfg_.seed, iteration};
    std::vector<uint64_t> seeds(rngs_.size());
    seq.generate(seeds.begin(), seeds.end());
    for (size_t i = 0; i < rngs_.size(); ++i) rngs_[i].seed(seeds[i]);
    return;
  }
  for (size_t i = 0; i < rngs_.size(); ++i) {
    std::istringstream ss(rng_states[i]);
    ss >> rngs_[i];
    if (!ss) throw std::runtime_error("bad rng state");
  }
}

}  // namespace pk
