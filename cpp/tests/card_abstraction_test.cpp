#include "abstraction/card_abstraction.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "abstraction/indexer.h"
#include "abstraction/kmeans.h"

#include <limits>
#include <random>

using namespace pk;
namespace fs = std::filesystem;

namespace {
constexpr int kK[4] = {169, 7, 9, 11};
const char* kFiles[4] = {nullptr, "flop.u16", "turn.u16", "river.u16"};

void write_bucket_file(const fs::path& p, uint64_t n, int k, uint64_t truncate_to = UINT64_MAX) {
  std::vector<uint16_t> v(std::min(n, truncate_to));
  for (uint64_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint16_t>(i % k);
  std::ofstream f(p, std::ios::binary);
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 2));
}

void write_meta(const fs::path& dir, int k2) {
  std::ofstream f(dir / "meta.json");
  f << "{\"name\": \"synthetic\", \"k\": [169, 7, " << k2 << ", 11], \"version\": 1, "
    << "\"seed\": 1, \"created\": \"test\"}\n";
}

// One synthetic abstraction shared by the tests (writing ~300 MB is slow).
const fs::path& synthetic_dir() {
  static const fs::path dir = [] {
    fs::path d = fs::temp_directory_path() / "pk_card_abstraction_test";
    fs::create_directories(d);
    HandIndexer ix;
    for (int s = 1; s <= 3; ++s) write_bucket_file(d / kFiles[s], ix.size(s), kK[s]);
    write_meta(d, kK[2]);
    return d;
  }();
  return dir;
}

fs::path broken_copy(const char* name) {
  fs::path d = fs::temp_directory_path() / name;
  fs::remove_all(d);
  fs::create_directories(d);
  for (const char* f : {"flop.u16", "turn.u16", "river.u16", "meta.json"})
    fs::create_symlink(synthetic_dir() / f, d / f);
  return d;
}
}  // namespace

TEST(CardAbstraction, LoadsAndLooksUpBuckets) {
  CardAbstraction ca = CardAbstraction::load(synthetic_dir());
  HandIndexer ix;
  auto hole = parse_cards("AsKd"), board = parse_cards("2c7h9dJsQh");
  EXPECT_EQ(ca.num_buckets(0), 169);
  EXPECT_EQ(ca.num_buckets(3), 11);
  EXPECT_EQ(ca.bucket(0, hole.data(), nullptr), ix.index(0, hole.data(), nullptr));
  EXPECT_EQ(ca.bucket(1, hole.data(), board.data()), ix.index(1, hole.data(), board.data()) % 7);
  EXPECT_EQ(ca.bucket(3, hole.data(), board.data()), ix.index(3, hole.data(), board.data()) % 11);
}

TEST(CardAbstraction, SuitPermutedInputsShareBucket) {
  CardAbstraction ca = CardAbstraction::load(synthetic_dir());
  auto h1 = parse_cards("AsKs"), b1 = parse_cards("2s7h9d");
  auto h2 = parse_cards("AhKh"), b2 = parse_cards("2h7s9d");
  EXPECT_EQ(ca.bucket(1, h1.data(), b1.data()), ca.bucket(1, h2.data(), b2.data()));
}

TEST(CardAbstraction, TruncatedFileThrows) {
  fs::path d = broken_copy("pk_ca_truncated");
  fs::remove(d / "turn.u16");
  write_bucket_file(d / "turn.u16", HandIndexer().size(2), kK[2], 1000);
  EXPECT_THROW(CardAbstraction::load(d), std::runtime_error);
  fs::remove_all(d);
}

TEST(CardAbstraction, MetaKSmallerThanBucketIdsThrows) {
  fs::path d = broken_copy("pk_ca_badmeta");
  fs::remove(d / "meta.json");
  write_meta(d, kK[2] - 1);
  EXPECT_THROW(CardAbstraction::load(d), std::runtime_error);
  fs::remove_all(d);
}

TEST(CardAbstraction, MissingDirectoryThrows) {
  EXPECT_THROW(CardAbstraction::load("/nonexistent/pk"), std::runtime_error);
}

TEST(CardAbstraction, MetaKLargerThanBucketIdsThrows) {
  fs::path d = broken_copy("pk_ca_bigmeta");
  fs::remove(d / "meta.json");
  write_meta(d, kK[2] + 1);
  EXPECT_THROW(CardAbstraction::load(d), std::runtime_error);
  fs::remove_all(d);
}

TEST(ClusterStreet, StreamingPathAssignsEveryPoint) {
  std::mt19937_64 rng(1);
  auto feat = [](uint64_t i, float* out) { out[0] = static_cast<float>((i % 3) * 10) + (i % 7) * 0.01f; };
  auto b = cluster_street(5000, 1, 3, Distance::L2, feat, rng, 1, /*max_sample=*/500);
  ASSERT_EQ(b.size(), 5000u);
  for (uint64_t i = 3; i < 5000; ++i) ASSERT_EQ(b[i], b[i % 3]) << i;
  EXPECT_NE(b[0], b[1]);
  EXPECT_NE(b[1], b[2]);
  EXPECT_NE(b[0], b[2]);
}

TEST(ClusterStreet, NonFiniteFeatureThrows) {
  std::mt19937_64 rng(1);
  auto feat = [](uint64_t i, float* out) {
    out[0] = i == 4321 ? std::numeric_limits<float>::quiet_NaN() : static_cast<float>(i % 3);
  };
  EXPECT_THROW(cluster_street(5000, 1, 3, Distance::L2, feat, rng, 1, 500), std::runtime_error);
}

TEST(AtomicWrite, ReplacesFileOnlyOnSuccess) {
  fs::path d = fs::temp_directory_path() / "pk_atomic_write";
  fs::remove_all(d);
  fs::create_directories(d);
  write_u16_atomic(d / "x.u16", {1, 2, 3});
  EXPECT_EQ(fs::file_size(d / "x.u16"), 6u);
  EXPECT_FALSE(fs::exists(d / "x.u16.tmp"));
  EXPECT_THROW(write_u16_atomic(d / "missing_dir" / "y.u16", {1}), std::runtime_error);
  fs::remove_all(d);
}

TEST(BeginBuild, RemovesStaleMeta) {
  fs::path d = fs::temp_directory_path() / "pk_begin_build";
  fs::remove_all(d);
  fs::create_directories(d);
  write_meta(d, 9);
  begin_build(d);
  EXPECT_FALSE(fs::exists(d / "meta.json"));
  EXPECT_THROW(CardAbstraction::load(d), std::runtime_error);
  fs::remove_all(d);
}
