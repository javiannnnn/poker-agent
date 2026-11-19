#include "abstraction/kmeans.h"

#include <gtest/gtest.h>

#include <random>
#include <set>

using namespace pk;

namespace {
std::vector<float> blobs(int per_blob, uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::normal_distribution<float> noise(0.0f, 0.1f);
  const float centres[3][2] = {{0, 0}, {10, 0}, {0, 10}};
  std::vector<float> data;
  for (auto& c : centres)
    for (int i = 0; i < per_blob; ++i) {
      data.push_back(c[0] + noise(rng));
      data.push_back(c[1] + noise(rng));
    }
  return data;
}

void expect_blocks_separated(const KMeansResult& r, int blocks, int per_block) {
  std::set<uint16_t> ids;
  for (int b = 0; b < blocks; ++b) {
    const uint16_t id = r.assignment[b * per_block];
    for (int i = 0; i < per_block; ++i) ASSERT_EQ(r.assignment[b * per_block + i], id);
    ids.insert(id);
  }
  EXPECT_EQ(ids.size(), static_cast<size_t>(blocks));
}
}  // namespace

TEST(KMeans, SeparatesWellSeparatedBlobs) {
  auto r = kmeans_fit(blobs(100, 1), 2, 3, Distance::L2, 7);
  expect_blocks_separated(r, 3, 100);
}

TEST(KMeans, EmdSeparatesHistogramShapes) {
  std::mt19937_64 rng(2);
  std::uniform_real_distribution<float> u(0.0f, 0.1f);
  std::vector<float> data;
  for (int peak : {2, 15, 28})
    for (int i = 0; i < 50; ++i) {
      std::vector<float> h(30, 0.0f);
      const float spill = u(rng);
      h[peak] = 1.0f - spill;
      h[peak + 1] = spill;
      data.insert(data.end(), h.begin(), h.end());
    }
  auto r = kmeans_fit(data, 30, 3, Distance::EMD, 3);
  expect_blocks_separated(r, 3, 50);
}

TEST(KMeans, RejectsBadK) {
  std::vector<float> data = {0, 1, 2};
  EXPECT_THROW(kmeans_fit(data, 1, 4, Distance::L2, 1), std::invalid_argument);
  EXPECT_THROW(kmeans_fit(data, 1, 1, Distance::L2, 1), std::invalid_argument);
}

TEST(KMeans, SameSeedSameResult) {
  auto data = blobs(100, 5);
  auto a = kmeans_fit(data, 2, 5, Distance::L2, 11);
  auto b = kmeans_fit(data, 2, 5, Distance::L2, 11);
  EXPECT_EQ(a.assignment, b.assignment);
  EXPECT_EQ(a.centroids, b.centroids);
}

TEST(KMeans, NoEmptyClusterWithDuplicatePoints) {
  std::vector<float> data;
  for (float v : {0.0f, 5.0f, 9.0f})
    for (int i = 0; i < 10; ++i) data.push_back(v);
  auto r = kmeans_fit(data, 1, 4, Distance::L2, 1);
  std::vector<int> count(4, 0);
  for (uint16_t a : r.assignment) ++count[a];
  for (int c = 0; c < 4; ++c) EXPECT_GT(count[c], 0) << c;
}

TEST(KMeans, NearestAgreesWithAssignment) {
  auto data = blobs(50, 9);
  auto r = kmeans_fit(data, 2, 4, Distance::L2, 2);
  for (size_t i = 0; i < r.assignment.size(); ++i)
    ASSERT_EQ(nearest(r, &data[i * 2], Distance::L2), r.assignment[i]) << i;
}
