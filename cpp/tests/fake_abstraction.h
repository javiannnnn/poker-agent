#pragma once
// Writes a synthetic abstraction directory: bucket(street, idx) = idx % k[street].

#include <array>
#include <filesystem>
#include <fstream>
#include <vector>

#include "abstraction/indexer.h"

namespace pk::test_support {

inline void write_fake_bucket_file(const std::filesystem::path& p, uint64_t n, int k,
                                   uint64_t truncate_to = UINT64_MAX) {
  std::vector<uint16_t> v(std::min(n, truncate_to));
  for (uint64_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint16_t>(i % k);
  std::ofstream f(p, std::ios::binary);
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 2));
}

inline void write_fake_meta(const std::filesystem::path& dir, std::array<int, 4> k) {
  std::ofstream f(dir / "meta.json");
  f << "{\"name\": \"synthetic\", \"k\": [" << k[0] << ", " << k[1] << ", " << k[2] << ", " << k[3]
    << "], \"version\": 1, \"seed\": 1, \"created\": \"test\"}\n";
}

// Creates (once per process per name) a full fake abstraction directory.
inline std::filesystem::path fake_abstraction(const std::string& name, std::array<int, 4> k) {
  const std::filesystem::path d = std::filesystem::temp_directory_path() / name;
  if (std::filesystem::exists(d / "meta.json")) return d;
  std::filesystem::create_directories(d);
  HandIndexer ix;
  const char* files[4] = {nullptr, "flop.u16", "turn.u16", "river.u16"};
  for (int s = 1; s <= 3; ++s) write_fake_bucket_file(d / files[s], ix.size(s), k[s]);
  write_fake_meta(d, k);
  return d;
}

}  // namespace pk::test_support
