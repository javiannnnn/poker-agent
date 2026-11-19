#include "abstraction/river_table.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "abstraction/features.h"

using namespace pk;

namespace {
std::filesystem::path temp_file(const char* name) {
  return std::filesystem::temp_directory_path() / name;
}
}  // namespace

TEST(RiverTable, BuildMatchesExactEhsOnSlice) {
  HandIndexer ix;
  RiverEhsTable t = RiverEhsTable::build(ix, 4, 0, 20000);
  for (uint64_t i = 0; i < 20000; i += 97) {
    Card h[2], b[5];
    ix.unindex(3, i, h, b);
    ASSERT_NEAR(t.at(i), river_ehs(h, b), 1.0 / 65535 + 1e-7) << i;
    ASSERT_EQ(t.lookup(h, b), t.at(i));
  }
}

TEST(RiverTable, SaveLoadRoundTrips) {
  HandIndexer ix;
  RiverEhsTable t = RiverEhsTable::build(ix, 4, 1000, 3000);
  auto path = temp_file("pk_river_ehs_test.u16");
  t.save(path);
  RiverEhsTable u = RiverEhsTable::load(path, ix);
  for (uint64_t i = 900; i < 3100; ++i) ASSERT_EQ(t.at(i), u.at(i)) << i;
  std::filesystem::remove(path);
}

TEST(RiverTable, LoadingTruncatedFileThrows) {
  HandIndexer ix;
  auto path = temp_file("pk_river_ehs_truncated.u16");
  {
    std::ofstream f(path, std::ios::binary);
    f << "short";
  }
  EXPECT_THROW(RiverEhsTable::load(path, ix), std::runtime_error);
  std::filesystem::remove(path);
}

TEST(RiverTable, AsFnUsesLookup) {
  HandIndexer ix;
  RiverEhsTable t = RiverEhsTable::build(ix, 4, 0, 100);
  Card h[2], b[5];
  ix.unindex(3, 42, h, b);
  EXPECT_EQ(t.as_fn()(h, b), t.at(42));
}
