#include "abstraction/river_table.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace pk {

RiverEhsTable RiverEhsTable::build(const HandIndexer& ix, int threads, uint64_t begin,
                                   uint64_t end) {
  RiverEhsTable t(ix);
  const int64_t lo = static_cast<int64_t>(begin);
  const int64_t hi = static_cast<int64_t>(std::min<uint64_t>(end, ix.size(3)));
#pragma omp parallel for schedule(dynamic, 4096) num_threads(threads)
  for (int64_t i = lo; i < hi; ++i) {
    Card h[2], b[5];
    ix.unindex(3, static_cast<uint64_t>(i), h, b);
    t.values_[i] = static_cast<uint16_t>(std::lround(river_ehs(h, b) * 65535.0));
  }
  return t;
}

void RiverEhsTable::save(const std::filesystem::path& path) const {
  const std::filesystem::path tmp = path.string() + ".tmp";  // atomic: never a partial table
  {
    std::ofstream f(tmp, std::ios::binary);
    f.write(reinterpret_cast<const char*>(values_.data()),
            static_cast<std::streamsize>(values_.size() * sizeof(uint16_t)));
    if (!f) throw std::runtime_error("failed to write " + tmp.string());
  }
  std::filesystem::rename(tmp, path);
}

RiverEhsTable RiverEhsTable::load(const std::filesystem::path& path, const HandIndexer& ix) {
  RiverEhsTable t(ix);
  const auto expected = t.values_.size() * sizeof(uint16_t);
  if (!std::filesystem::exists(path) || std::filesystem::file_size(path) != expected)
    throw std::runtime_error(path.string() + ": missing or wrong size");
  std::ifstream f(path, std::ios::binary);
  f.read(reinterpret_cast<char*>(t.values_.data()), static_cast<std::streamsize>(expected));
  if (!f) throw std::runtime_error("failed to read " + path.string());
  return t;
}

RiverEhsFn RiverEhsTable::as_fn() const {
  return [this](const Card h[2], const Card b[5]) { return lookup(h, b); };
}

}  // namespace pk
