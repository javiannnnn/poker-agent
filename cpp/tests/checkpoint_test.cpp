#include "cfr/checkpoint.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "kuhn.h"

using namespace pk;
namespace fs = std::filesystem;

namespace {
MccfrConfig cfg(int threads = 1) {
  MccfrConfig c;
  c.threads = threads;
  c.discount_every = 300;
  c.discount_until = 1500;
  return c;
}
fs::path tmp(const char* name) { return fs::temp_directory_path() / name; }
const std::string kMeta = "{\"k\": [3, 1, 1, 1]}";
}  // namespace

TEST(Checkpoint, ResumeIsBitIdenticalToStraightRun) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer straight(t, d, cfg());
  straight.run(2000);

  MccfrTrainer first(t, d, cfg());
  first.run(1000);
  const fs::path f = tmp("pk_ckpt_resume.bin");
  save_checkpoint(f, first, t, kMeta);
  EXPECT_FALSE(fs::exists(f.string() + ".tmp"));

  MccfrTrainer resumed(t, d, cfg());
  load_checkpoint(f, resumed, t, kMeta);
  EXPECT_EQ(resumed.iteration(), 1000u);
  EXPECT_EQ(resumed.discounts(), first.discounts());
  resumed.run(1000);
  EXPECT_EQ(resumed.strategy_sums(), straight.strategy_sums());
  EXPECT_EQ(resumed.hi_regrets(), straight.hi_regrets());
  EXPECT_EQ(resumed.lo_regrets(), straight.lo_regrets());
  fs::remove(f);
}

TEST(Checkpoint, DifferentTreeIsRejected) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, cfg());
  tr.run(10);
  const fs::path f = tmp("pk_ckpt_tree.bin");
  save_checkpoint(f, tr, t, kMeta);
  BettingTree other = BettingTree::build(BettingAbstraction::preset("tiny"));
  EXPECT_THROW(load_checkpoint(f, tr, other, kMeta), std::runtime_error);
  fs::remove(f);
}

TEST(Checkpoint, DifferentAbstractionIsRejected) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, cfg());
  const fs::path f = tmp("pk_ckpt_meta.bin");
  save_checkpoint(f, tr, t, kMeta);
  EXPECT_THROW(load_checkpoint(f, tr, t, "{\"k\": [3, 2, 1, 1]}"), std::runtime_error);
  fs::remove(f);
}

TEST(Checkpoint, TruncatedFileIsRejected) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer tr(t, d, cfg());
  const fs::path f = tmp("pk_ckpt_trunc.bin");
  save_checkpoint(f, tr, t, kMeta);
  fs::resize_file(f, fs::file_size(f) - 4);
  EXPECT_THROW(load_checkpoint(f, tr, t, kMeta), std::runtime_error);
  fs::remove(f);
}

TEST(Checkpoint, DifferentThreadCountResumesWithReseededRng) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer one(t, d, cfg(1));
  one.run(500);
  const fs::path f = tmp("pk_ckpt_threads.bin");
  save_checkpoint(f, one, t, kMeta);
  MccfrTrainer four(t, d, cfg(4));
  load_checkpoint(f, four, t, kMeta);
  EXPECT_EQ(four.iteration(), 500u);
  EXPECT_EQ(four.hi_regrets(), one.hi_regrets());
  EXPECT_EQ(four.lo_regrets(), one.lo_regrets());
  four.run(500);
  EXPECT_EQ(four.iteration(), 1000u);
  fs::remove(f);
}

TEST(Checkpoint, FailedLoadLeavesTrainerUntouched) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer a(t, d, cfg());
  a.run(100);
  const fs::path f = tmp("pk_ckpt_untouched.bin");
  save_checkpoint(f, a, t, kMeta);
  fs::resize_file(f, fs::file_size(f) - 4);
  MccfrTrainer b(t, d, cfg());
  b.run(300);
  const auto hi_regrets = b.hi_regrets();
  const auto lo_regrets = b.lo_regrets();
  const auto sums = b.strategy_sums();
  EXPECT_THROW(load_checkpoint(f, b, t, kMeta), std::runtime_error);
  EXPECT_EQ(b.hi_regrets(), hi_regrets);
  EXPECT_EQ(b.lo_regrets(), lo_regrets);
  EXPECT_EQ(b.strategy_sums(), sums);
  EXPECT_EQ(b.iteration(), 300u);
  fs::remove(f);
}

TEST(Checkpoint, RotatingSaveKeepsPreviousAndLoadLatestFallsBack) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  const fs::path dir = tmp("pk_ckpt_rotate");
  fs::remove_all(dir);
  fs::create_directories(dir);
  MccfrTrainer tr(t, d, cfg());
  tr.run(100);
  save_rotating(dir, tr, t, kMeta);
  tr.run(100);
  save_rotating(dir, tr, t, kMeta);
  EXPECT_TRUE(fs::exists(dir / "checkpoint.bin"));
  EXPECT_TRUE(fs::exists(dir / "checkpoint.prev.bin"));

  MccfrTrainer fresh(t, d, cfg());
  EXPECT_EQ(load_latest(dir, fresh, t, kMeta), dir / "checkpoint.bin");
  EXPECT_EQ(fresh.iteration(), 200u);

  fs::resize_file(dir / "checkpoint.bin", 10);  // e.g. killed mid-write by an older binary
  MccfrTrainer fallback(t, d, cfg());
  EXPECT_EQ(load_latest(dir, fallback, t, kMeta), dir / "checkpoint.prev.bin");
  EXPECT_EQ(fallback.iteration(), 100u);

  fs::remove(dir / "checkpoint.prev.bin");
  MccfrTrainer none(t, d, cfg());
  EXPECT_THROW(load_latest(dir, none, t, kMeta), std::runtime_error);
  fs::remove_all(dir);
}

TEST(Checkpoint, ReadsLegacyV2NodeMajorCheckpoint) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  MccfrTrainer ref(t, d, cfg());
  ref.run(500);

  // Synthesize a PKCFR002 (node-major float regrets + double strategy sums) file.
  const fs::path f = tmp("pk_ckpt_v2_legacy.bin");
  {
    std::ofstream out(f, std::ios::binary);
    auto put_u64 = [&](uint64_t v) { out.write(reinterpret_cast<const char*>(&v), 8); };
    auto put_str = [&](const std::string& s) {
      put_u64(s.size());
      out.write(s.data(), static_cast<std::streamsize>(s.size()));
    };
    out.write("PKCFR002", 8);
    put_u64(t.fingerprint());
    put_str(kMeta);
    put_u64(ref.iteration());
    put_u64(ref.discounts());
    put_u64(1);
    std::ostringstream rng_ss;
    rng_ss << std::mt19937_64(42);
    put_str(rng_ss.str());
    put_u64(8);  // double sums

    std::vector<float> old_reg;
    std::vector<double> old_sum;
    for (uint32_t nd = 0; nd < t.num_nodes(); ++nd) {
      const Node& node = t.node(nd);
      if (node.player == -1) continue;
      for (int b = 0; b < ref.num_buckets(node.street); ++b) {
        const size_t idx = ref.infoset_index(nd, static_cast<uint16_t>(b));
        for (int a = 0; a < node.num_actions; ++a) {
          old_reg.push_back(static_cast<float>(ref.get_regret_chips(idx + a)));
          old_sum.push_back(ref.get_strategy_sum(idx + a));
        }
      }
    }
    put_u64(old_reg.size());
    out.write(reinterpret_cast<const char*>(old_reg.data()), static_cast<std::streamsize>(old_reg.size() * 4));
    put_u64(old_sum.size());
    out.write(reinterpret_cast<const char*>(old_sum.data()), static_cast<std::streamsize>(old_sum.size() * 8));
  }

  MccfrTrainer loaded(t, d, cfg());
  load_checkpoint(f, loaded, t, kMeta);
  EXPECT_EQ(loaded.iteration(), ref.iteration());
  EXPECT_EQ(loaded.discounts(), ref.discounts());
  for (uint32_t nd = 0; nd < t.num_nodes(); ++nd) {
    if (t.node(nd).player == -1) continue;
    for (int b = 0; b < ref.num_buckets(t.node(nd).street); ++b) {
      const auto a = loaded.average_strategy(nd, static_cast<uint16_t>(b));
      const auto e = ref.average_strategy(nd, static_cast<uint16_t>(b));
      ASSERT_EQ(a.size(), e.size());
      for (size_t i = 0; i < a.size(); ++i) EXPECT_NEAR(a[i], e[i], 1e-4f);
    }
  }
  fs::remove(f);
}

TEST(Checkpoint, StreamingSaveMatchesSyncAndSupportsCancel) {
  BettingTree t = kuhn::build_tree();
  kuhn::Dealer d;
  const fs::path dir = tmp("pk_ckpt_streaming");
  fs::remove_all(dir);
  fs::create_directories(dir);

  MccfrTrainer tr(t, d, cfg());
  tr.run(1000);
  const CheckpointSnapshot snap = capture_snapshot(tr);
  std::atomic<bool> cancel_false{false};
  EXPECT_TRUE(save_rotating_streaming(dir, snap, tr, t, kMeta, &cancel_false));
  EXPECT_TRUE(fs::exists(dir / "checkpoint.bin"));
  EXPECT_FALSE(fs::exists(dir / "checkpoint.new.bin.tmp"));

  MccfrTrainer loaded(t, d, cfg());
  load_checkpoint(dir / "checkpoint.bin", loaded, t, kMeta);
  EXPECT_EQ(loaded.iteration(), 1000u);
  EXPECT_EQ(loaded.hi_regrets(), tr.hi_regrets());
  EXPECT_EQ(loaded.lo_regrets(), tr.lo_regrets());
  EXPECT_EQ(loaded.strategy_sums(), tr.strategy_sums());

  tr.run(500);
  const CheckpointSnapshot snap2 = capture_snapshot(tr);
  std::atomic<bool> cancel_true{true};
  EXPECT_FALSE(save_rotating_streaming(dir, snap2, tr, t, kMeta, &cancel_true));
  EXPECT_FALSE(fs::exists(dir / "checkpoint.new.bin.tmp"));
  // Existing checkpoint.bin must remain untouched at iteration 1000.
  MccfrTrainer still_old(t, d, cfg());
  load_checkpoint(dir / "checkpoint.bin", still_old, t, kMeta);
  EXPECT_EQ(still_old.iteration(), 1000u);
  fs::remove_all(dir);
}
