// pk_train --name NAME --abstraction DIR --betting PRESET [--threads N] [--seed S]
//          (--iterations N | --minutes M) [--checkpoint-minutes 30] [--out DIR] [--resume]
//          [--discount-every N] [--discount-until N]
//          [--dcfr-alpha A] [--dcfr-beta B] [--dcfr-gamma G]
//          [--prune-after N] [--prune-threshold R] [--prune-thresholds P0,P1,P2,P3]
//          [--prune-prob P] [--strategy-every K]
//          [--strategy-weight-gamma G] [--strategy-weight-period N]
//          [--sync-checkpoint]
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <thread>

#include "abstraction/card_abstraction.h"
#include "cfr/betting.h"
#include "cfr/checkpoint.h"
#include "cfr/dealer.h"
#include "cfr/mccfr.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {
volatile std::sig_atomic_t g_stop = 0;
pk::MccfrTrainer* g_trainer = nullptr;
extern "C" void on_stop_signal(int) {
  g_stop = 1;
  if (g_trainer) g_trainer->request_stop();
}

int usage() {
  std::cerr << "usage: pk_train --name NAME --abstraction DIR --betting PRESET "
               "(--iterations N | --minutes M) [--threads N] [--seed S] "
               "[--checkpoint-minutes M] [--out DIR] [--resume] "
               "[--sync-checkpoint] [--no-final-checkpoint] [--no-signal-checkpoint] "
               "[--discount-every N] [--discount-until N]\n";
  return 2;
}

std::string read_file(const fs::path& p) {
  std::ifstream f(p);
  if (!f) throw std::runtime_error("cannot read " + p.string());
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

double seconds_since(Clock::time_point t) {
  return std::chrono::duration<double>(Clock::now() - t).count();
}
}  // namespace

int main(int argc, char** argv) {
  std::map<std::string, std::string> opt;
  bool resume = false;
  bool sync_checkpoint = false;
  bool discount_progressive = false;
  bool no_final_checkpoint = false;
  bool no_signal_checkpoint = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--resume") {
      resume = true;
    } else if (a == "--sync-checkpoint") {
      sync_checkpoint = true;
    } else if (a == "--discount-progressive") {
      discount_progressive = true;
    } else if (a == "--no-final-checkpoint") {
      no_final_checkpoint = true;
    } else if (a == "--no-signal-checkpoint") {
      no_signal_checkpoint = true;
    } else if (a.rfind("--", 0) == 0 && i + 1 < argc) {
      opt[a.substr(2)] = argv[++i];
    } else {
      return usage();
    }
  }
  if (!opt.count("name") || !opt.count("abstraction") || !opt.count("betting") ||
      (opt.count("iterations") == opt.count("minutes")))
    return usage();

  try {
    pk::MccfrConfig cfg;
    cfg.threads = opt.count("threads") ? std::stoi(opt["threads"])
                                       : static_cast<int>(std::thread::hardware_concurrency());
    if (opt.count("seed")) cfg.seed = std::stoull(opt["seed"]);
    if (opt.count("discount-every")) cfg.discount_every = std::stoull(opt["discount-every"]);
    cfg.discount_progressive = discount_progressive;
    if (opt.count("discount-until")) {
      const uint64_t du = std::stoull(opt["discount-until"]);
      cfg.discount_until = (discount_progressive && du == 0) ? UINT64_MAX : du;
    } else if (discount_progressive) {
      cfg.discount_until = UINT64_MAX;
    }
    if (opt.count("dcfr-alpha")) cfg.dcfr_alpha = std::stod(opt["dcfr-alpha"]);
    if (opt.count("dcfr-beta")) cfg.dcfr_beta = std::stod(opt["dcfr-beta"]);
    if (opt.count("dcfr-gamma")) cfg.dcfr_gamma = std::stod(opt["dcfr-gamma"]);
    if (opt.count("prune-after")) cfg.prune_after = std::stoull(opt["prune-after"]);
    if (opt.count("prune-threshold")) cfg.prune_threshold = std::stof(opt["prune-threshold"]);
    if (opt.count("prune-thresholds")) {
      std::stringstream ss(opt["prune-thresholds"]);
      std::string part;
      int idx = 0;
      while (std::getline(ss, part, ',') && idx < 4) cfg.prune_thresholds[idx++] = std::stof(part);
      if (idx != 4 || ss.good()) throw std::invalid_argument("--prune-thresholds expects 4 comma-separated floats");
    }
    if (opt.count("prune-pot-scales")) {
      std::stringstream ss(opt["prune-pot-scales"]);
      std::string part;
      int idx = 0;
      while (std::getline(ss, part, ',') && idx < 4) cfg.prune_pot_scales[idx++] = std::stof(part);
      if (idx != 4 || ss.good()) throw std::invalid_argument("--prune-pot-scales expects 4 comma-separated floats");
    }
    if (opt.count("prune-prob")) cfg.prune_prob = std::stod(opt["prune-prob"]);
    if (opt.count("strategy-every")) cfg.strategy_every = static_cast<uint32_t>(std::stoul(opt["strategy-every"]));
    if (opt.count("strategy-weight-gamma")) cfg.strategy_weight_gamma = std::stod(opt["strategy-weight-gamma"]);
    if (opt.count("strategy-weight-period")) cfg.strategy_weight_period = std::stoull(opt["strategy-weight-period"]);
    if (cfg.strategy_every < 1) throw std::invalid_argument("--strategy-every must be >= 1");
    const double ckpt_minutes = opt.count("checkpoint-minutes") ? std::stod(opt["checkpoint-minutes"]) : 30;
    const char* home = std::getenv("HOME");
    const fs::path out = opt.count("out") ? fs::path(opt["out"])
                                          : fs::path(home ? home : ".") / ".cache/poker_agent/blueprints" / opt["name"];
    fs::create_directories(out);

    const fs::path abs_dir = opt["abstraction"];
    const std::string meta = read_file(abs_dir / "meta.json");
    const pk::CardAbstraction ca = pk::CardAbstraction::load(abs_dir);
    const pk::HunlDealer dealer = pk::HunlDealer::from_abstraction(ca);
    const pk::BettingTree tree = pk::BettingTree::build(pk::BettingAbstraction::preset(opt["betting"]));
    pk::MccfrTrainer trainer(tree, dealer, cfg);
    std::cout << "tree nodes " << tree.num_nodes() << ", infoset-actions " << trainer.num_infoset_actions()
              << ", memory " << trainer.memory_bytes() / 1e9 << " GB, threads " << cfg.threads
              << ", prune_after " << cfg.prune_after << ", strategy_every " << cfg.strategy_every << std::endl;
    if (resume) {
      const fs::path used = pk::load_latest(out, trainer, tree, meta);
      std::cout << "resumed at iteration " << trainer.iteration() << " from " << used << std::endl;
    }
    {
      std::ofstream info(out / "run.txt");
      info << "betting " << opt["betting"] << "\nabstraction " << fs::absolute(abs_dir).string() << "\n";
    }

    const auto start = Clock::now();
    auto last_ckpt = start;
    const uint64_t start_iter = trainer.iteration();
    const uint64_t target_iters = opt.count("iterations") ? start_iter + std::stoull(opt["iterations"]) : UINT64_MAX;
    const double target_seconds = opt.count("minutes") ? std::stod(opt["minutes"]) * 60 : 1e300;
    uint64_t chunk = 10000;

    auto print_stats = [&](const char* why) {
      const double el = seconds_since(start);
      std::cout << "[" << why << "] iteration " << trainer.iteration() << ", elapsed " << el << " s, "
                << (trainer.iteration() - start_iter) / std::max(el, 1e-9) << " it/s, nonfinite "
                << trainer.count_nonfinite() << std::endl;
    };

    auto checkpoint = [&](const char* why) {
      pk::save_rotating(out, trainer, tree, meta);
      print_stats(why);
      last_ckpt = Clock::now();
    };

    std::thread bg_ckpt;
    std::atomic<bool> bg_ckpt_done{true};
    std::atomic<bool> bg_ckpt_cancel{false};

    g_trainer = &trainer;
    std::signal(SIGTERM, on_stop_signal);  // spot preemption notice
    std::signal(SIGINT, on_stop_signal);
    while (trainer.iteration() < target_iters && seconds_since(start) < target_seconds && !g_stop) {
      const uint64_t step = std::min(chunk, target_iters - trainer.iteration());
      if (bg_ckpt.joinable()) {
        if (bg_ckpt_done.load(std::memory_order_acquire) || trainer.will_discount_in(step)) {
          bg_ckpt.join();
          trainer.set_defer_sum_rescale(false);
        }
      }
      const auto t0 = Clock::now();
      trainer.run(step);
      const double dt = seconds_since(t0);
      // Aim for ~5 s chunks so time limits and checkpoints stay responsive.
      chunk = std::max<uint64_t>(1000, static_cast<uint64_t>(chunk * std::clamp(5.0 / std::max(dt, 1e-3), 0.5, 2.0)));
      if (seconds_since(last_ckpt) >= ckpt_minutes * 60) {
        if (!sync_checkpoint) {
          if (bg_ckpt.joinable()) {
            bg_ckpt.join();
            trainer.set_defer_sum_rescale(false);
          }
          const double el = seconds_since(start);
          const uint64_t it = trainer.iteration();
          const double ips = (it - start_iter) / std::max(el, 1e-9);
          const size_t nf = trainer.count_nonfinite();
          pk::CheckpointSnapshot snap = pk::capture_snapshot(trainer);
          bg_ckpt_done.store(false, std::memory_order_release);
          bg_ckpt_cancel.store(false, std::memory_order_relaxed);
          trainer.set_defer_sum_rescale(true);
          bg_ckpt = std::thread([&, snap = std::move(snap), el, it, ips, nf]() {
            try {
              if (pk::save_rotating_streaming(out, snap, trainer, tree, meta, &bg_ckpt_cancel)) {
                std::cout << "[checkpoint] iteration " << it << ", elapsed " << el << " s, "
                          << ips << " it/s, nonfinite " << nf << std::endl;
              }
            } catch (const std::exception& e) {
              std::cerr << "background checkpoint error: " << e.what() << "\n" << std::flush;
            }
            bg_ckpt_done.store(true, std::memory_order_release);
          });
          last_ckpt = Clock::now();
        } else {
          checkpoint("checkpoint");
        }
      }
    }
    g_trainer = nullptr;
    if (bg_ckpt.joinable()) {
      if (g_stop) bg_ckpt_cancel.store(true, std::memory_order_relaxed);
      bg_ckpt.join();
      trainer.set_defer_sum_rescale(false);
    }
    if (g_stop ? no_signal_checkpoint : no_final_checkpoint) {
      print_stats(g_stop ? "signal" : "final");
    } else {
      checkpoint(g_stop ? "signal" : "final");
    }
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
