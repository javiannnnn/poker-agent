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
  EXPECT_EQ(resumed.hi_sums(), straight.hi_sums());
  EXPECT_EQ(resumed.lo_sums(), straight.lo_sums());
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
  const auto hi_sums = b.hi_sums();
  const auto lo_sums = b.lo_sums();
  EXPECT_THROW(load_checkpoint(f, b, t, kMeta), std::runtime_error);
  EXPECT_EQ(b.hi_regrets(), hi_regrets);
  EXPECT_EQ(b.lo_regrets(), lo_regrets);
  EXPECT_EQ(b.hi_sums(), hi_sums);
  EXPECT_EQ(b.lo_sums(), lo_sums);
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
  EXPECT_EQ(loaded.hi_sums(), tr.hi_sums());
  EXPECT_EQ(loaded.lo_sums(), tr.lo_sums());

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

TEST(Checkpoint, V4LoSumRescaleAndStrategyTableRoundTrip) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  // Build a tiny synthetic dealer with 2 buckets per street on streets 1..3.
  struct TinyDealer : Dealer {
    int num_buckets(int s) const override { return s == 0 ? 3 : 2; }
    Deal deal(std::mt19937_64& rng) const override {
      Deal d{};
      for (int p = 0; p < 2; ++p) {
        d.bucket[p][0] = static_cast<uint16_t>(rng() % 3);
        for (int s = 1; s < 4; ++s) d.bucket[p][s] = static_cast<uint16_t>(rng() % 2);
      }
      d.showdown = static_cast<int8_t>((rng() % 3) - 1);
      return d;
    }
  } d;
  const std::string meta = "{\"k\": [3, 2, 2, 2]}";
  MccfrConfig c;
  c.threads = 2;
  c.discount_every = 0;
  c.strategy_weight_gamma = 2.0;
  c.strategy_weight_period = 10;
  MccfrTrainer tr(t, d, c);
  // Seed a turn/river entry near 2^31 to prove automatic lo_sum_shift rescaling preserves ratios.
  ASSERT_GT(tr.lo_count(), 0u);
  uint32_t turn_node = 0;
  for (uint32_t nd = 0; nd < t.num_nodes(); ++nd) {
    if (t.node(nd).player != -1 && t.node(nd).street == 2 && t.node(nd).num_actions >= 2) {
      turn_node = nd;
      break;
    }
  }
  const size_t base = tr.infoset_index(turn_node, 0);
  tr.set_strategy_sum(base, 1e7);
  tr.set_strategy_sum(base + 1, 3e7);
  EXPECT_GT(tr.lo_sum_shift(), 0u);
  const auto avg_before = tr.average_strategy(turn_node, 0);
  EXPECT_NEAR(avg_before[0], 0.25f, 1e-3f);
  EXPECT_NEAR(avg_before[1], 0.75f, 1e-3f);

  tr.run(2000);
  const fs::path f = tmp("pk_ckpt_v4_hunl.bin");
  save_checkpoint(f, tr, t, meta);

  MccfrTrainer loaded(t, d, c);
  load_checkpoint(f, loaded, t, meta);
  EXPECT_EQ(loaded.lo_sum_shift(), tr.lo_sum_shift());
  EXPECT_EQ(loaded.hi_sums(), tr.hi_sums());
  EXPECT_EQ(loaded.lo_sums(), tr.lo_sums());

  const StrategyTable st = load_strategy_table(f, t, {3, 2, 2, 2}, meta);
  EXPECT_EQ(st.iteration(), tr.iteration());
  const auto from_tr = tr.average_strategy(turn_node, 0);
  const auto from_st = st.average_strategy(turn_node, 0);
  ASSERT_EQ(from_tr.size(), from_st.size());
  for (size_t i = 0; i < from_tr.size(); ++i) EXPECT_NEAR(from_st[i], from_tr[i], 1e-3f);
  fs::remove(f);
}

TEST(Checkpoint, V4HiSumRescalePreservesRatiosAndRoundTrips) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  struct TinyDealer : Dealer {
    int num_buckets(int s) const override { return s == 0 ? 3 : 2; }
    Deal deal(std::mt19937_64& rng) const override {
      Deal d{};
      for (int p = 0; p < 2; ++p) {
        d.bucket[p][0] = static_cast<uint16_t>(rng() % 3);
        for (int s = 1; s < 4; ++s) d.bucket[p][s] = static_cast<uint16_t>(rng() % 2);
      }
      d.showdown = static_cast<int8_t>((rng() % 3) - 1);
      return d;
    }
  } d;
  const std::string meta = "{\"k\": [3, 2, 2, 2]}";
  MccfrConfig c;
  c.threads = 2;
  c.discount_every = 0;
  c.strategy_weight_gamma = 2.0;
  c.strategy_weight_period = 10;
  MccfrTrainer tr(t, d, c);
  const size_t base = tr.infoset_index(0, 0);
  // Seed preflop sums past 2^62 / 65536 (~7e13) to trigger automatic hi_sum_shift rescaling.
  tr.set_strategy_sum(base, 1e15);
  tr.set_strategy_sum(base + 1, 3e15);
  EXPECT_GT(tr.hi_sum_shift(), 0u);
  const auto avg_before = tr.average_strategy(0, 0);
  EXPECT_NEAR(avg_before[0], 0.25f, 1e-4f);
  EXPECT_NEAR(avg_before[1], 0.75f, 1e-4f);

  tr.run(2000);
  const fs::path f = tmp("pk_ckpt_v4_hisum.bin");
  save_checkpoint(f, tr, t, meta);

  MccfrTrainer loaded(t, d, c);
  load_checkpoint(f, loaded, t, meta);
  EXPECT_EQ(loaded.hi_sum_shift(), tr.hi_sum_shift());
  EXPECT_EQ(loaded.hi_sums(), tr.hi_sums());

  const StrategyTable st = load_strategy_table(f, t, {3, 2, 2, 2}, meta);
  const auto from_tr = tr.average_strategy(0, 0);
  const auto from_st = st.average_strategy(0, 0);
  ASSERT_EQ(from_tr.size(), from_st.size());
  for (size_t i = 0; i < from_tr.size(); ++i) EXPECT_NEAR(from_st[i], from_tr[i], 1e-3f);
  fs::remove(f);
}

TEST(Checkpoint, ReadsLegacyV3MixedPlayerCheckpoint) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  struct TinyDealer : Dealer {
    int num_buckets(int s) const override { return s == 0 ? 3 : 2; }
    Deal deal(std::mt19937_64& rng) const override {
      Deal d{};
      for (int p = 0; p < 2; ++p) {
        d.bucket[p][0] = static_cast<uint16_t>(rng() % 3);
        for (int s = 1; s < 4; ++s) d.bucket[p][s] = static_cast<uint16_t>(rng() % 2);
      }
      d.showdown = static_cast<int8_t>((rng() % 3) - 1);
      return d;
    }
  } d;
  const std::string meta = "{\"k\": [3, 2, 2, 2]}";
  MccfrConfig c;
  c.threads = 1;
  c.discount_every = 0;
  MccfrTrainer ref(t, d, c);
  ref.run(1000);

  // Synthesize a PKCFR003 mixed-player bucket-major checkpoint (int64 hi regrets, int32 lo regrets,
  // uint64 sums scaled by kSumScale=65536).
  const std::array<int, 4> nb = {3, 2, 2, 2};
  std::array<std::vector<uint32_t>, 4> s_nodes;
  std::array<size_t, 4> old_sa{};
  for (uint32_t nd = 0; nd < t.num_nodes(); ++nd) {
    const Node& node = t.node(nd);
    if (node.player == -1) continue;
    s_nodes[node.street].push_back(nd);
    old_sa[node.street] += node.num_actions;
  }

  std::vector<int64_t> v3_hi_reg;
  std::vector<int32_t> v3_lo_reg;
  std::vector<uint64_t> v3_sums;
  for (int s = 0; s < 4; ++s) {
    for (int b = 0; b < nb[s]; ++b) {
      for (uint32_t nd : s_nodes[s]) {
        const Node& node = t.node(nd);
        const size_t base = ref.infoset_index(nd, static_cast<uint16_t>(b));
        for (int a = 0; a < node.num_actions; ++a) {
          const double rc = ref.get_regret_chips(base + a);
          if (s <= 1) v3_hi_reg.push_back(static_cast<int64_t>(std::llround(rc * kHiRegretScale)));
          else v3_lo_reg.push_back(static_cast<int32_t>(std::llround(rc * kLoRegretScale)));
          v3_sums.push_back(static_cast<uint64_t>(std::llround(ref.get_strategy_sum(base + a) * kSumScale)));
        }
      }
    }
  }

  const fs::path f = tmp("pk_ckpt_v3_legacy.bin");
  {
    std::ofstream out(f, std::ios::binary);
    auto put_u64 = [&](uint64_t v) { out.write(reinterpret_cast<const char*>(&v), 8); };
    auto put_str = [&](const std::string& s) {
      put_u64(s.size());
      out.write(s.data(), static_cast<std::streamsize>(s.size()));
    };
    out.write("PKCFR003", 8);
    put_u64(t.fingerprint());
    put_str(meta);
    put_u64(ref.iteration());
    put_u64(ref.discounts());
    const auto rngs = ref.rng_states();
    put_u64(rngs.size());
    for (const auto& r : rngs) put_str(r);
    put_u64(v3_hi_reg.size());
    out.write(reinterpret_cast<const char*>(v3_hi_reg.data()), static_cast<std::streamsize>(v3_hi_reg.size() * 8));
    put_u64(v3_lo_reg.size());
    out.write(reinterpret_cast<const char*>(v3_lo_reg.data()), static_cast<std::streamsize>(v3_lo_reg.size() * 4));
    put_u64(v3_sums.size());
    out.write(reinterpret_cast<const char*>(v3_sums.data()), static_cast<std::streamsize>(v3_sums.size() * 8));
  }

  MccfrTrainer loaded(t, d, c);
  load_checkpoint(f, loaded, t, meta);
  EXPECT_EQ(loaded.iteration(), ref.iteration());
  EXPECT_EQ(loaded.hi_sum_shift(), 0u);
  EXPECT_EQ(loaded.lo_sum_shift(), 0u);
  EXPECT_EQ(loaded.hi_regrets(), ref.hi_regrets());
  EXPECT_EQ(loaded.lo_regrets(), ref.lo_regrets());

  const StrategyTable st = load_strategy_table(f, t, nb, meta);
  for (uint32_t nd = 0; nd < t.num_nodes(); ++nd) {
    if (t.node(nd).player == -1) continue;
    for (int b = 0; b < nb[t.node(nd).street]; ++b) {
      const auto a_ld = loaded.average_strategy(nd, static_cast<uint16_t>(b));
      const auto a_st = st.average_strategy(nd, static_cast<uint16_t>(b));
      const auto a_ref = ref.average_strategy(nd, static_cast<uint16_t>(b));
      ASSERT_EQ(a_ld.size(), a_ref.size());
      ASSERT_EQ(a_st.size(), a_ref.size());
      for (size_t i = 0; i < a_ref.size(); ++i) {
        EXPECT_NEAR(a_ld[i], a_ref[i], 1e-4f);
        EXPECT_NEAR(a_st[i], a_ref[i], 1e-4f);
      }
    }
  }
  fs::remove(f);
}

TEST(Checkpoint, ReadsLegacyV3WithLoSumRescale) {
  BettingTree t = BettingTree::build(BettingAbstraction::preset("tiny"));
  struct TinyDealer : Dealer {
    int num_buckets(int s) const override { return s == 0 ? 3 : 2; }
    Deal deal(std::mt19937_64&) const override { return Deal{}; }
  } d;
  const std::string meta = "{\"k\": [3, 2, 2, 2]}";
  MccfrConfig c;
  c.threads = 1;
  c.discount_every = 0;
  MccfrTrainer ref(t, d, c);

  const std::array<int, 4> nb = {3, 2, 2, 2};
  size_t hi_sa = 0, lo_sa = 0, sum_total = 0;
  uint32_t target_nd = UINT32_MAX;
  size_t target_sum_off = 0;
  for (int s = 0; s < 4; ++s) {
    size_t street_sa = 0;
    size_t off_in_street_b0 = 0;
    bool found_in_street = false;
    for (uint32_t nd = 0; nd < t.num_nodes(); ++nd) {
      const Node& node = t.node(nd);
      if (node.player == -1 || node.street != s) continue;
      if (s == 2 && !found_in_street && node.num_actions >= 2) {
        target_nd = nd;
        target_sum_off = sum_total + off_in_street_b0;
        found_in_street = true;
      }
      off_in_street_b0 += node.num_actions;
      street_sa += node.num_actions;
    }
    if (s <= 1) hi_sa += static_cast<size_t>(nb[s]) * street_sa;
    else lo_sa += static_cast<size_t>(nb[s]) * street_sa;
    sum_total += static_cast<size_t>(nb[s]) * street_sa;
  }
  ASSERT_NE(target_nd, UINT32_MAX);

  std::vector<int64_t> v3_hi_reg(hi_sa, 0);
  std::vector<int32_t> v3_lo_reg(lo_sa, 0);
  std::vector<uint64_t> v3_sums(sum_total, 0);
  // Trigger lo_sum_shift > 0 (threshold 0x80000000 after >> 8) while keeping 1:3 ratio exact.
  v3_sums[target_sum_off] = uint64_t{1} << 41;
  v3_sums[target_sum_off + 1] = uint64_t{3} << 41;

  const fs::path f = tmp("pk_ckpt_v3_lo_rescale.bin");
  {
    std::ofstream out(f, std::ios::binary);
    auto put_u64 = [&](uint64_t v) { out.write(reinterpret_cast<const char*>(&v), 8); };
    auto put_str = [&](const std::string& s) {
      put_u64(s.size());
      out.write(s.data(), static_cast<std::streamsize>(s.size()));
    };
    out.write("PKCFR003", 8);
    put_u64(t.fingerprint());
    put_str(meta);
    put_u64(ref.iteration());
    put_u64(ref.discounts());
    const auto rngs = ref.rng_states();
    put_u64(rngs.size());
    for (const auto& r : rngs) put_str(r);
    put_u64(v3_hi_reg.size());
    out.write(reinterpret_cast<const char*>(v3_hi_reg.data()), static_cast<std::streamsize>(v3_hi_reg.size() * 8));
    put_u64(v3_lo_reg.size());
    out.write(reinterpret_cast<const char*>(v3_lo_reg.data()), static_cast<std::streamsize>(v3_lo_reg.size() * 4));
    put_u64(v3_sums.size());
    out.write(reinterpret_cast<const char*>(v3_sums.data()), static_cast<std::streamsize>(v3_sums.size() * 8));
  }

  MccfrTrainer loaded(t, d, c);
  load_checkpoint(f, loaded, t, meta);
  EXPECT_EQ(loaded.hi_sum_shift(), 0u);
  EXPECT_GT(loaded.lo_sum_shift(), 0u);

  const StrategyTable st = load_strategy_table(f, t, nb, meta);
  const auto a_ld = loaded.average_strategy(target_nd, 0);
  const auto a_st = st.average_strategy(target_nd, 0);
  ASSERT_GE(a_ld.size(), 2u);
  ASSERT_EQ(a_st.size(), a_ld.size());
  EXPECT_NEAR(a_ld[0], 0.25f, 1e-4f);
  EXPECT_NEAR(a_ld[1], 0.75f, 1e-4f);
  EXPECT_NEAR(a_st[0], 0.25f, 1e-4f);
  EXPECT_NEAR(a_st[1], 0.75f, 1e-4f);
  fs::remove(f);
}
