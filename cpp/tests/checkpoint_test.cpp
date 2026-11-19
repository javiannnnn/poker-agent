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
  EXPECT_EQ(resumed.regrets(), straight.regrets());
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
  EXPECT_EQ(four.regrets(), one.regrets());
  four.run(500);
  EXPECT_EQ(four.iteration(), 1000u);
  fs::remove(f);
}
